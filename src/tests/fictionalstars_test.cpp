#include <gtest/gtest.h>
#include <SDL_image.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <thread>
#include <set>
#include "../classes/fictionalstars.h"
#include "../classes/planetnames.h"
#include "../classes/galaxyimage.h"
#include "../classes/wdcolor.h"
#include "../classes/moon.h"
#include "../classes/cat.h"
#include "../classes/exocons.h"
#include "../housekeeping.h"
#include "universe_fixture.h"

using namespace alienorum;

class FictionalStarsTest : public UniverseFixture
{
    protected:
    FictionalGalaxy model;
    FictionalRegion region;
    std::filesystem::path temporary;
    void SetUp() override
    {
        UniverseFixture::SetUp();
        Star::load_main_seq_dat();
        make_star("Sun");
        favestars.clear();
        model.key = "TEST";
        model.code = "TEST";
        model.name = "Test galaxy";
        model.east = Point(1, 0, 0);
        model.height_axis = Point(0, 1, 0);
        model.south = Point(0, 0, 1);
        model.origin_mly = Point(20, 30, 40);
        model.radius_ly = 50000;
        region.region_id = "RTEST";
        region.star_count = 500;
        region.center_ly = Point(25000, 0, 0);
        region.seed = 7519;
        region.planetary_systems = false;
        temporary = std::filesystem::temp_directory_path() / ("alienorum_fictional_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(temporary);
    }
    void TearDown() override
    {
        for (int i = 0; cels[i]; ++i)
            if (cels[i]->typeclass() == class_star && static_cast<Star*>(cels[i])->multisys)
            {
                auto* system = static_cast<Star*>(cels[i])->multisys;
                system->unlink();
                delete system;
            }
        favestars.clear();
        delete_the_universe();
        std::filesystem::remove_all(temporary);
        UniverseFixture::TearDown();
    }
};

TEST_F(FictionalStarsTest, PreviewIsDeterministicAndDoesNotAlterTheUniverse)
{
    auto first = generate_fictional_stars(model, region);
    auto second = generate_fictional_stars(model, region);
    ASSERT_TRUE(first.error.empty()) << first.error;
    ASSERT_EQ(first.stars.size(), 500u);
    ASSERT_EQ(second.stars.size(), first.stars.size());
    EXPECT_EQ(ncelobjs, 1);
    EXPECT_EQ(first.stars.front()->origname.substr(0, 2), "F-");
    EXPECT_NE(first.stars.front()->origname, "F-000001");
    std::set<std::string> identities;
    for (size_t i = 0; i < first.stars.size(); ++i)
    {
        EXPECT_EQ(first.stars[i]->to_json(), second.stars[i]->to_json()) << i;
        EXPECT_TRUE(identities.insert(first.stars[i]->fictional_origin.at("id")).second);
        EXPECT_EQ(first.stars[i]->HD, 0u);
        EXPECT_EQ(first.stars[i]->HIP, 0u);
        EXPECT_EQ(first.stars[i]->gaia_source_id, 0u);
        EXPECT_TRUE(first.stars[i]->user_added);
        EXPECT_FALSE(first.stars[i]->known_poles);
    }
    EXPECT_EQ(first.stars.front()->orbit, nullptr);
    EXPECT_TRUE(first.stars.front()->is_sunlike());
    EXPECT_GT(first.clusters, 0);
    EXPECT_GT(first.systems, 1);
    EXPECT_LT(first.systems, int(first.stars.size()));
}

TEST_F(FictionalStarsTest, FalloffPreservesNearbyDwarfsAndBrightDistantStars)
{
    region.star_count = 3000;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty());
    EXPECT_GT(batch.nearby, 0);
    EXPECT_LT(batch.nearby, 0.4*region.star_count);
    int far = 0, dwarfs = 0, giants = 0, white_dwarfs = 0, companions = 0;
    for (const auto& star : batch.stars)
    {
        const Point delta = (star->location.system_center - model.world_offset(region.center_ly))*(1/light_year);
        const double distance = delta.magnitude();
        EXPECT_LE(distance, region.radius_ly + 1e-5);
        if (distance > 25.001 && !star->orbit)
        {
            EXPECT_LE(star->absolute_magnitude + 5*log10(distance*light_year/(10*parsec)), 6.501) << star->name;
        }
        if (distance > 100) ++far;
        if (star->spectral_type[0] == 'M' && star->is_main_sequence()) ++dwarfs;
        if (strstr(star->spectral_type, "III")) ++giants;
        if (star->is_white_dwarf()) ++white_dwarfs;
        if (star->orbit)
        {
            ++companions;
            EXPECT_GT(star->orbit->period, 0);
            EXPECT_LT(star->orbit->eccentricity, 1);
            EXPECT_NE(star->multisys->get_member('A'), nullptr);
        }
        EXPECT_GT(star->mass, 0);
        EXPECT_GT(star->volumetric_mean_radius, 0);
        EXPECT_GT(star->temperature, 0);
        EXPECT_GT(star->sidereal_rotational_period, 0);
        EXPECT_TRUE(std::isfinite(star->absolute_magnitude));
        EXPECT_TRUE(std::isfinite(star->metallicity));
    }
    EXPECT_GT(far, 0);
    EXPECT_GT(dwarfs, 20);
    EXPECT_GT(giants, 0);
    EXPECT_GT(white_dwarfs, 0);
    EXPECT_GT(companions, 100);
}

TEST_F(FictionalStarsTest, RemotePositionsAndIndependentPlanesSurviveUpdates)
{
    auto batch = generate_fictional_stars(model, region);
    double mean_y = 0, mean_y2 = 0;
    int systems = 0;
    for (const auto& star : batch.stars)
    {
        const Rotation equatorial = star->location.equatorial_plane;
        const Rotation plane = star->location.local_system_plane;
        star->update_location(J2000_TIME_T + 10*oneyear);
        EXPECT_EQ(star->location.galactic_center.to_json(), model.origin_mly.to_json());
        const double elapsed = 10*oneyear+oneday*(J2000-star->epoch);
        const Point expected = star->fictional_epoch_position+star->fictional_space_velocity*elapsed;
        EXPECT_NEAR(star->location.system_center.distance_to(expected), 0, 1e6);
        EXPECT_DOUBLE_EQ(star->location.equatorial_plane.a, equatorial.a);
        EXPECT_DOUBLE_EQ(star->location.local_system_plane.a, plane.a);
        EXPECT_FALSE(star->known_poles);
        if (!star->orbit)
        {
            const Point pole = rotate3D(Point(0, 1, 0), center, plane.v, -plane.a);
            mean_y += pole.y;
            mean_y2 += pole.y*pole.y;
            ++systems;
        }
    }
    EXPECT_NEAR(mean_y/systems, 0, 0.12);
    EXPECT_NEAR(mean_y2/systems, 1.0/3, 0.10);
}

TEST_F(FictionalStarsTest, SaveImportPreservesIdentityAfterRenamingAndAllCompanionLinks)
{
    region.star_count = 120;
    auto batch = generate_fictional_stars(model, region);
    const auto original = batch.stars.front()->location.to_json();
    std::string message;
    ASSERT_TRUE(batch.install(message)) << message;
    EXPECT_EQ(ncelobjs, 121);
    Star* anchor = static_cast<Star*>(cels[1]);
    strcpy(anchor->name, "A renamed destination");
    anchor->user_edited = false;
    const auto file = temporary / "universe.json";
    {
        std::fstream output(file, std::ios::out);
        ASSERT_TRUE(Serialization::save_all(output, cels, true));
    }
    json records;
    std::ifstream(file) >> records;
    for (const auto& record : records)
    {
        EXPECT_EQ(record.at("fic"), 1);
        EXPECT_TRUE(record.contains("absmagn"));
        EXPECT_TRUE(record.contains("dist"));
        EXPECT_FALSE(record.contains("space_vel"));
        EXPECT_FALSE(record.at("stsys").contains("slot"));
        if (record.contains("strot"))
        {
            EXPECT_TRUE(record.at("strot").contains("est"));
            EXPECT_TRUE(record.at("strot").contains("incl_suppl"));
            EXPECT_TRUE(record.at("strot").contains("node_suppl"));
            EXPECT_FALSE(record.at("strot").contains("src"));
        }
        for (const char* field : {"HD", "HR", "HIP", "SAO", "SB9", "Gliese", "Flamsteed", "FlamsteedNo",
            "Bayer", "BayerGrkno", "CCDM", "WD", "gaia_source_id", "gaia_g_magnitude", "gaia_wd_name",
            "appmagn", "fictional_origin", "home_world", "known_poles", "rot_axis_known", "orb_cen_cds", "transparent_clouds"})
            EXPECT_FALSE(record.contains(field)) << field;
        if (record.contains("stmet")) EXPECT_FALSE(record.at("stmet").contains("src"));
    }
    records = Serialization::expand_document(std::move(records));
    ASSERT_EQ(records.size(), 120u);
    set_center_objects();
    for (int repeat = 0; repeat < 2; ++repeat)
    {
        std::fstream input(file, std::ios::in);
        ASSERT_TRUE(Serialization::load_all(input, cels, MAX_CELOBJS));
        EXPECT_EQ(ncelobjs, 121);
    }
    EXPECT_EQ(cels[1], anchor);
    EXPECT_STREQ(anchor->name, "A renamed destination");
    Point original_center;
    original_center.from_json(original.at("system_center"));
    EXPECT_NEAR((anchor->location.system_center-original_center).magnitude(), 0, 1e-6);
    json actual_location = anchor->location.to_json();
    actual_location["system_center"] = original.at("system_center");
    // Equivalent planes can inherit their parent's axis during serialization.
    for (const char* plane : {"local_system_plane", "orbital_plane", "equatorial_plane"})
    {
        const auto& expected = original.at(plane);
        const auto& actual = actual_location.at(plane);
        EXPECT_NEAR(actual.at("a").get<double>(), expected.at("a").get<double>(), 1e-12);
        Point a, b;
        a.from_json(actual.at("v"));
        b.from_json(expected.at("v"));
        const double length_a = std::hypot(a.x, a.y, a.z), length_b = std::hypot(b.x, b.y, b.z);
        if (length_a > 0 && length_b > 0)
        {
            EXPECT_LE((a * (1 / length_a) - b * (1 / length_b)).magnitude(), 8 * std::numeric_limits<double>::epsilon());
        }
        else
        {
            EXPECT_EQ(a.to_json(), b.to_json());
        }
        actual_location[plane] = expected;
    }
    EXPECT_EQ(actual_location, original);
    for (int i = 1; cels[i]; ++i)
    {
        Star* star = static_cast<Star*>(cels[i]);
        EXPECT_FALSE(star->known_poles);
        EXPECT_TRUE(star->fictional_origin.is_object());
        if (star->orbit)
        {
            ASSERT_NE(star->orbit->center, nullptr);
            ASSERT_NE(star->multisys, nullptr);
            EXPECT_EQ(star->multisys->get_member('A'), star->cenobj);
        }
    }
}

TEST_F(FictionalStarsTest, CancellationCapacityAndDuplicateRegionsDoNotPartiallyInsert)
{
    std::atomic<bool> cancelled{true};
    auto cancelled_batch = generate_fictional_stars(model, region, &cancelled);
    EXPECT_TRUE(cancelled_batch.stars.empty());
    EXPECT_FALSE(cancelled_batch.error.empty());
    auto first = generate_fictional_stars(model, region);
    auto duplicate = generate_fictional_stars(model, region);
    std::string message;
    ASSERT_TRUE(first.install(message));
    EXPECT_FALSE(duplicate.install(message));
    EXPECT_EQ(ncelobjs, 501);
    const int original_count = ncelobjs;
    ncelobjs = MAX_CELOBJS-2;
    EXPECT_FALSE(duplicate.install(message));
    ncelobjs = original_count;
    EXPECT_EQ(ncelobjs, 501);
}

TEST_F(FictionalStarsTest, OverlappingRegionsWithDifferentIdentitiesAreAllowed)
{
    auto first = generate_fictional_stars(model, region);
    region.region_id = "ROVERLAP";
    for (const auto& star : first.stars)
    {
        region.reserved_names.emplace_back(star->name);
        region.reserved_names.push_back(star->origname);
    }
    auto other = generate_fictional_stars(model, region);
    std::string message;
    ASSERT_TRUE(first.install(message));
    ASSERT_TRUE(other.install(message));
    EXPECT_EQ(ncelobjs, 1001);
}

TEST_F(FictionalStarsTest, ImageSamplingLinearizesPixelsWrapsThePanoramaAndIgnoresDisplay)
{
    const auto file = temporary / "field.png";
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, 4, 2, 32, SDL_PIXELFORMAT_RGBA32);
    ASSERT_NE(surface, nullptr);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x)
        {
            auto* pixel = static_cast<unsigned char*>(surface->pixels) + y*surface->pitch + x*4;
            pixel[0] = x < 2 ? 128 : 255;
            pixel[1] = 0;
            pixel[2] = x < 2 ? 255 : 0;
            pixel[3] = 255;
        }
    ASSERT_EQ(IMG_SavePNG(surface, file.string().c_str()), 0);
    SDL_FreeSurface(surface);
    FictionalImage image;
    ASSERT_TRUE(image.load(file.string(), true));
    EXPECT_NEAR(image.sample(0.125, 0.5).x, 0.21586, 1e-4);
    EXPECT_EQ(image.sample(0, 0.5).to_json(), image.sample(1, 0.5).to_json());
    EXPECT_EQ(image.sample(-0.01, 0.5).to_json(), image.sample(0.99, 0.5).to_json());
    EXPECT_FALSE(image.hash.empty());
    model.image = image;
    model.image.panoramic = false;
    EXPECT_GT(model.population_color(Point(-25000, 0, 0)).z,
        model.population_color(Point(25000, 0, 0)).z);
}

TEST_F(FictionalStarsTest, FramesSupportMilkyWaySpheroidsIrregularsAndMissingImages)
{
    Galaxy galaxy;
    strcpy(galaxy.name, "A galaxy with no image");
    galaxy.right_ascension = 0.8;
    galaxy.declination = 0.3;
    galaxy.volumetric_mean_radius = 30000*light_year;
    galaxy.PGC = 9999999;
    galaxy.inclination = 1.2;
    galaxy.position_angle = 0.5;
    for (double morphology : {-5.0, 3.0, 10.0})
    {
        galaxy.morphological_T = morphology;
        galaxy.T_known = true;
        const auto frame = FictionalGalaxy::from_galaxy(galaxy);
        const Point input(1234, 56, -789);
        EXPECT_NEAR(frame.disk_offset(frame.world_offset(input)).distance_to(input), 0, 1e-8);
        EXPECT_FALSE(frame.image.available());
        EXPECT_GT(frame.density(input), 0);
        EXPECT_FALSE(frame.inside(Point(1e10, 0, 0)));
    }
    galaxy.reference_galaxy = true;
    auto milky = FictionalGalaxy::from_galaxy(galaxy);
    EXPECT_EQ(milky.key, "MW");
    const Point disk(1234, 567, 890);
    EXPECT_NEAR(milky.disk_offset(milky.world_offset(disk)).distance_to(disk), 0, 1e-8);
    EXPECT_NEAR(milky.from_milky_ray(0, 0, 8200*parsec/light_year).magnitude(), 0, 1e-8);
}

TEST_F(FictionalStarsTest, DefaultBudgetBenchmark)
{
    region.star_count = 10000;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    EXPECT_EQ(batch.stars.size(), 10000u);
    EXPECT_GT(batch.estimated_save_bytes, 0u);
    std::cout << "Fictional benchmark: " << batch.stars.size() << " stars, " << batch.systems
        << " systems, " << batch.elapsed_seconds << " seconds, estimated JSON "
        << batch.estimated_save_bytes/(1024.0*1024) << " MiB" << std::endl;
    std::string message;
    ASSERT_TRUE(batch.install(message)) << message;
    const auto save_start = std::chrono::steady_clock::now();
    const auto file = temporary / "default_population.json";
    {
        std::fstream output(file, std::ios::out);
        ASSERT_TRUE(Serialization::save_all(output, cels, true));
    }
    const auto save_end = std::chrono::steady_clock::now();
    {
        std::fstream input(file, std::ios::in);
        ASSERT_TRUE(Serialization::load_all(input, cels, MAX_CELOBJS));
    }
    EXPECT_EQ(ncelobjs, 10001);
    std::cout << "Fictional save benchmark: " << std::filesystem::file_size(file)/(1024.0*1024)
        << " MiB, save " << std::chrono::duration<double>(save_end-save_start).count()
        << " seconds, reload " << std::chrono::duration<double>(std::chrono::steady_clock::now()-save_end).count()
        << " seconds" << std::endl;
}

TEST_F(FictionalStarsTest, BluePixelsFavorYoungHotPopulationsAndBrightnessWeightsDensity)
{
    region.star_count = 1500;
    region.clusters = false;
    model.image.width = model.image.height = 1;
    model.image.rgb = {1, 0.1, 0.01};
    auto red = generate_fictional_stars(model, region);
    model.image.rgb = {0.01, 0.1, 1};
    auto blue = generate_fictional_stars(model, region);
    int red_hot = 0, blue_hot = 0;
    double red_age = 0, blue_age = 0;
    for (const auto& star : red.stars)
    {
        if (star->temperature > 10000) ++red_hot;
        red_age += star->fictional_origin.at("age_gyr").get<double>();
    }
    for (const auto& star : blue.stars)
    {
        if (star->temperature > 10000) ++blue_hot;
        blue_age += star->fictional_origin.at("age_gyr").get<double>();
        double metal, uncertainty;
        EXPECT_TRUE(star->calibrated_iron_abundance(metal, uncertainty));
    }
    EXPECT_GT(blue_hot, red_hot + 20);
    EXPECT_LT(blue_age, red_age);
    model.image.rgb = {0.01, 0.01, 0.01};
    const double dim = model.density(region.center_ly);
    model.image.rgb = {0.8, 0.8, 0.8};
    EXPECT_GT(model.density(region.center_ly), dim*10);
}

TEST_F(FictionalStarsTest, LongGalaxyNamesKeepDistinctCountersAndRejectOversizedIdentifiers)
{
    Galaxy galaxy;
    strcpy(galaxy.name, "A long fictional galaxy designation");
    galaxy.volumetric_mean_radius = 50000*light_year;
    auto frame = FictionalGalaxy::from_galaxy(galaxy);
    region.region_id = fictional_region_id();
    auto batch = generate_fictional_stars(frame, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    std::set<std::string> names;
    for (const auto& star : batch.stars)
    {
        EXPECT_LT(strlen(star->name), size_t(name_max_len));
        EXPECT_TRUE(names.insert(star->name).second);
        EXPECT_EQ(star->namelen, strlen(star->name));
    }
    region.region_id = std::string(80, 'X');
    auto invalid = generate_fictional_stars(frame, region);
    EXPECT_FALSE(invalid.error.empty());
    EXPECT_TRUE(invalid.stars.empty());
}

TEST_F(FictionalStarsTest, FreshUniverseReloadRetainsSyntheticPhysicsWithoutSourceFiles)
{
    region.star_count = 80;
    auto batch = generate_fictional_stars(model, region);
    std::string message;
    ASSERT_TRUE(batch.install(message));
    static_cast<Star*>(cels[1])->is_faved = true;
    std::vector<json> expected;
    for (int i = 1; cels[i]; ++i) expected.push_back(static_cast<Star*>(cels[i])->to_json());
    const auto file = temporary / "fresh.json";
    {
        std::fstream output(file, std::ios::out);
        ASSERT_TRUE(Serialization::save_all(output, cels, true));
    }
    for (int i = 1; cels[i]; ++i)
        if (static_cast<Star*>(cels[i])->multisys)
        {
            auto* system = static_cast<Star*>(cels[i])->multisys;
            system->unlink();
            delete system;
        }
    delete_the_universe();
    make_star("Sun");
    std::fstream input(file, std::ios::in);
    ASSERT_TRUE(Serialization::load_all(input, cels, MAX_CELOBJS));
    EXPECT_EQ(ncelobjs, 81);
    ASSERT_EQ(favestars.size(), 1u);
    EXPECT_EQ(favestars.front()->fictional_origin.at("id"), expected.front().at("fictional_origin").at("id"));
    for (const auto& record : expected)
    {
        Star* restored = nullptr;
        for (int i = 1; cels[i]; ++i)
        {
            Star* candidate = static_cast<Star*>(cels[i]);
            if (candidate->fictional_origin.at("id") == record.at("fictional_origin").at("id")) restored = candidate;
        }
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->location.galactic_center.to_json(), record.at("location").at("galactic_center"));
        EXPECT_NEAR(restored->location.equatorial_plane.a*fiftyseven,
            record.at("location").at("equatorial_plane").at("a").get<double>(), 1e-10);
        EXPECT_NEAR(restored->absolute_magnitude, record.at("absolute_magnitude").get<double>(), .0005);
        EXPECT_DOUBLE_EQ(restored->mass, record.at("mass"));
        const auto system_id = record.at("stellar_system").at("system");
        int members = 0;
        for (const auto& other : expected) if (other.at("stellar_system").at("system") == system_id) ++members;
        if (members == 1)
        {
            EXPECT_EQ(restored->multisys, nullptr);
        }
        EXPECT_FALSE(restored->known_poles);
        EXPECT_TRUE(restored->user_added);
    }
}

TEST_F(FictionalStarsTest, CatalogWriterExcludesSyntheticStarsAndImportsRejectDuplicateIdentity)
{
    region.star_count = 1;
    auto batch = generate_fictional_stars(model, region);
    struct Writer : CatalogReader
    {
        using CatalogReader::write_condensed_star_cat_line;
    } catalog;
    FILE* output = tmpfile();
    ASSERT_NE(output, nullptr);
    catalog.write_condensed_star_cat_line(output, batch.stars.front().get());
    EXPECT_EQ(ftell(output), 0);
    fclose(output);
    json a = batch.stars.front()->to_json();
    json b = a;
    b["!name"] = "Different display name";
    json all = {{"first", a}, {"second", b}};
    const auto file = temporary / "duplicates.json";
    std::ofstream(file) << all;
    std::fstream input(file, std::ios::in);
    EXPECT_FALSE(Serialization::load_all(input, cels, MAX_CELOBJS));
    EXPECT_EQ(ncelobjs, 1);
}

TEST_F(FictionalStarsTest, ExistingConstellationGeneratorAcceptsGeneratedVantageAndProducesLines)
{
    region.star_count = 10000;
    auto batch = generate_fictional_stars(model, region);
    std::string message;
    ASSERT_TRUE(batch.install(message));
    std::string vantage;
    EXPECT_TRUE(ExoConsGenerator::check_should_generate_for(static_cast<Star*>(cels[1]), vantage));
    std::vector<Constellation> generated;
    const auto start = std::chrono::steady_clock::now();
    ExoConsGenerator::generate_constellations(static_cast<Star*>(cels[1]), generated);
    int lines = 0;
    for (const auto& constellation : generated)
    {
        lines += constellation.lines.size();
    }
    EXPECT_GT(lines, 0);
    std::cout << "Fictional constellation benchmark: " << lines << " lines in "
        << std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count() << " seconds" << std::endl;
}

TEST_F(FictionalStarsTest, VisibleRemoteStarsSurviveCullingAtTheGeneratedCenter)
{
    const double old_zoom = zoom, old_brightness = global_brightness;
    zoom = global_brightness = 1;
    auto batch = generate_fictional_stars(model, region);
    CelestialLocation vantage = batch.stars.front()->location;
    int visible = 0;
    for (const auto& star : batch.stars)
    {
        if (star.get() == batch.stars.front().get()) continue;
        const double magnitude = star->viewer_magnitude(vantage);
        if (magnitude < normal_best_mag_limit-0.01)
        {
            ++visible;
            EXPECT_TRUE(star->is_really_truly_in_visible_box(Point(vantage)))
                << star->name << " magnitude " << magnitude;
        }
        CelestialLocation far = star->location;
        far.system_center += Point(1000000*light_year, 0, 0);
        EXPECT_FALSE(star->is_really_truly_in_visible_box(Point(far)));
    }
    EXPECT_GT(visible, 30);
    zoom = old_zoom;
    global_brightness = old_brightness;
}

TEST_F(FictionalStarsTest, InvalidStagedPhysicsCannotPartiallyEnterTheUniverse)
{
    auto batch = generate_fictional_stars(model, region);
    ASSERT_FALSE(batch.stars.empty());
    batch.stars.back()->temperature = NAN;
    std::string message;
    EXPECT_FALSE(batch.install(message));
    EXPECT_EQ(ncelobjs, 1);
    EXPECT_FALSE(message.empty());
}

TEST_F(FictionalStarsTest, MidGenerationCancellationLeavesNoLiveObjects)
{
    region.star_count = 100000;
    std::atomic<bool> cancel{false};
    std::atomic<int> progress{0};
    auto future = std::async(std::launch::async, [&]()
    {
        return generate_fictional_stars(model, region, &cancel, &progress);
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (progress.load() < 100 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    cancel.store(true);
    auto batch = future.get();
    EXPECT_TRUE(batch.stars.empty());
    EXPECT_FALSE(batch.error.empty());
    EXPECT_EQ(ncelobjs, 1);
}

TEST_F(FictionalStarsTest, SystemsRespectMinimumSpacingIncludingTheCenterAndClusters)
{
    for (double spacing : {1.0, 2.0, 5.0})
    {
        region.minimum_spacing_ly = spacing;
        auto batch = generate_fictional_stars(model, region);
        ASSERT_TRUE(batch.error.empty()) << spacing << ": " << batch.error;
        std::vector<Point> systems;
        for (const auto& star : batch.stars)
        {
            if (star->orbit) continue;
            Point p = star->location.system_center*(1/light_year);
            for (Point other : systems) EXPECT_GE(p.distance_to(other), spacing-1e-7);
            systems.push_back(p);
        }
        EXPECT_GT(systems.size(), 100u);
    }
}

TEST_F(FictionalStarsTest, ImpossibleSpacingReturnsAnErrorInsteadOfOverlappingSystems)
{
    region.star_count = 2;
    region.radius_ly = 1;
    region.minimum_spacing_ly = 5;
    auto batch = generate_fictional_stars(model, region);
    EXPECT_FALSE(batch.error.empty());
    EXPECT_TRUE(batch.stars.empty());
    EXPECT_EQ(ncelobjs, 1);
}

TEST_F(FictionalStarsTest, SectorCodesAreShortRestrictedAndSeparateFromPersistentIdentity)
{
    for (int i = 0; i < 1000; ++i)
    {
        const std::string code = fictional_region_id();
        ASSERT_EQ(code.size(), 4u);
        for (int digit = 0; digit < 3; ++digit)
            EXPECT_NE(std::string("2357").find(code[digit]), std::string::npos);
        EXPECT_NE(std::string("BCDJLMNPQRVW").find(code[3]), std::string::npos);
    }
    region.star_count = 1;
    region.region_id = fictional_region_id();
    region.identity = fictional_population_id();
    auto a = generate_fictional_stars(model, region);
    const std::string identity = a.stars.front()->fictional_origin.at("id");
    region.identity = fictional_population_id();
    auto b = generate_fictional_stars(model, region);
    EXPECT_NE(identity, b.stars.front()->fictional_origin.at("id"));
    std::string message;
    ASSERT_TRUE(a.install(message));
    EXPECT_NE(fictional_region_id(), region.region_id);
    const auto collision_file = temporary / "sector_collision.json";
    json collision = {{b.stars.front()->name, b.stars.front()->to_json()}};
    std::ofstream(collision_file) << collision;
    std::fstream input(collision_file, std::ios::in);
    EXPECT_FALSE(Serialization::load_all(input, cels, MAX_CELOBJS));
    EXPECT_EQ(ncelobjs, 2);
    EXPECT_EQ(static_cast<Star*>(cels[1])->fictional_origin.at("id"), identity);
}

TEST_F(FictionalStarsTest, SolarLikePopulationAcrossIndependentDraws)
{
    region.star_count = 10000;
    double nearby10 = 0, nearby25 = 0, visible = 0, overbright_total = 0;
    double color_counts[6] = {};
    const double color_edges[] = {-10, 0, 0.3, 0.6, 1, 1.5, 10};
    std::vector<double> giant_distances;
    for (uint64_t draw : {1, 42, 7519, 2026, 8675309})
    {
        region.seed = draw;
        auto batch = generate_fictional_stars(model, region);
        ASSERT_TRUE(batch.error.empty()) << batch.error;
        int count10 = 0, count25 = 0, bright = 0, overbright = 0;
        double nearest_giant = 1e300;
        for (const auto& star : batch.stars)
        {
            if (star.get() == batch.stars.front().get()) continue;
            const double radius = (star->location.system_center-model.world_offset(region.center_ly)).magnitude()/light_year;
            if (radius <= 10) ++count10;
            if (radius <= 25) ++count25;
            const double apparent = star->absolute_magnitude+5*log10(radius*light_year/(10*parsec));
            if (apparent < -1) ++overbright;
            if (apparent <= 6.5)
            {
                ++bright;
                for (int bin = 0; bin < 6; ++bin)
                    if (star->BV_color >= color_edges[bin] && star->BV_color < color_edges[bin+1]) ++color_counts[bin];
            }
            if (!star->is_white_dwarf() && star->volumetric_mean_radius > 3*solar_radius
                && star->absolute_magnitude < 3.5 && strstr(star->spectral_type, "II"))
                nearest_giant = std::min(nearest_giant, radius);
            if (star->is_main_sequence())
            {
                const double age = star->fictional_origin.at("age_gyr").get<double>();
                EXPECT_LE(age, 10*pow(star->mass/solar_mass, -2.5)+1e-6) << star->name;
            }
        }
        EXPECT_LT(count10, 45);
        EXPECT_LT(count25, 400);
        EXPECT_LE(overbright, 12);
        nearby10 += count10;
        nearby25 += count25;
        visible += bright;
        overbright_total += overbright;
        giant_distances.push_back(nearest_giant);
        std::cout << "Population draw " << draw << ": 10ly=" << count10 << " 25ly=" << count25
            << " visible=" << bright << " nearest giant=" << nearest_giant << " ly" << std::endl;
    }
    // CNS5 gives 12 objects within 10 ly and 181 within 25 ly in the local catalog.
    EXPECT_GT(nearby10/5, 5);
    EXPECT_LT(nearby10/5, 25);
    EXPECT_GT(nearby25/5, 140);
    EXPECT_LT(nearby25/5, 240);
    EXPECT_LT(overbright_total/5, 5);
    EXPECT_GT(visible/5, 5000);
    EXPECT_LT(visible/5, 8500);
    std::sort(giant_distances.begin(), giant_distances.end());
    EXPECT_GT(giant_distances[2], 15);
    EXPECT_LT(giant_distances[2], 90);
    const double solar_colors[] = {1205.0/7805, 1684.0/7805, 1158.0/7805, 1191.0/7805, 1996.0/7805, 571.0/7805};
    for (int bin = 0; bin < 6; ++bin)
    {
        EXPECT_NEAR(color_counts[bin]/visible, solar_colors[bin], 0.04) << "B-V bin " << bin;
        std::cout << "Visible color fraction " << bin << ": " << color_counts[bin]/visible << std::endl;
    }
}

TEST_F(FictionalStarsTest, EverySystemRecordsAndRespectsItsOwnSpacing)
{
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    std::vector<const Star*> systems;
    double smallest = 5, largest = 1;
    std::map<int, double> cluster_ages;
    for (const auto& star : batch.stars)
    {
        const int cluster = star->fictional_origin.at("cluster").get<int>();
        if (cluster >= 0)
        {
            const double age = star->fictional_origin.at("age_gyr").get<double>();
            const auto entry = cluster_ages.emplace(cluster, age);
            EXPECT_DOUBLE_EQ(entry.first->second, age);
        }
        if (star->orbit) continue;
        const double spacing = star->fictional_origin.at("minimum_spacing_ly").get<double>();
        EXPECT_GE(spacing, 1);
        EXPECT_LE(spacing, 5);
        smallest = std::min(smallest, spacing);
        largest = std::max(largest, spacing);
        for (const Star* other : systems)
        {
            const double exclusion = std::max(spacing, other->fictional_origin.at("minimum_spacing_ly").get<double>());
            EXPECT_GE(star->location.system_center.distance_to(other->location.system_center)/light_year, exclusion-1e-6);
        }
        systems.push_back(star.get());
    }
    EXPECT_LT(smallest, 1.5);
    EXPECT_GT(largest, 4.5);
}

TEST_F(FictionalStarsTest, FaceOnSamplingCropsPaddingWithoutCroppingPanoramas)
{
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, 100, 80, 32, SDL_PIXELFORMAT_RGBA32);
    ASSERT_NE(surface, nullptr);
    SDL_FillRect(surface, nullptr, SDL_MapRGBA(surface->format, 0, 0, 0, 255));
    SDL_Rect content{20, 10, 60, 60};
    SDL_FillRect(surface, &content, SDL_MapRGBA(surface->format, 180, 100, 40, 255));
    const auto file = temporary / "bordered.bmp";
    ASSERT_EQ(SDL_SaveBMP(surface, file.c_str()), 0);
    SDL_FreeSurface(surface);
    FictionalImage image;
    ASSERT_TRUE(image.load(file.string(), false));
    EXPECT_EQ(image.width, 64);
    EXPECT_EQ(image.height, 64);
    EXPECT_GT(image.sample(0.5, 0.5).x, 0.4);
    ASSERT_TRUE(image.load(file.string(), true));
    EXPECT_EQ(image.width, 100);
    EXPECT_EQ(image.height, 80);
}

TEST_F(FictionalStarsTest, CompanionDesignationsShareTheirPrimarySystemNumber)
{
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty());
    int number = 0, companions = 0;
    std::set<int> catalog_numbers;
    for (const auto& star : batch.stars)
    {
        if (!star->orbit)
        {
            ++number;
            ASSERT_EQ(star->origname.substr(0, 2), "F-");
            ASSERT_EQ(star->origname.size(), 8u);
            const int catalog_number = std::stoi(star->origname.substr(2));
            EXPECT_GT(catalog_number, 0);
            EXPECT_LE(catalog_number, 999999);
            EXPECT_TRUE(catalog_numbers.insert(catalog_number).second);
        }
        else
        {
            ++companions;
            const char member = star->fictional_origin.at("component").get<int>();
            const std::string expected = star->cenobj->origname+" "+member;
            EXPECT_EQ(star->origname, expected);
        }
    }
    EXPECT_GT(companions, 0);
    EXPECT_EQ(number, batch.systems);
}

TEST_F(FictionalStarsTest, CatalogPrefixAcceptsEightAlphanumericCharactersAndRejectsInvalidValues)
{
    region.star_count = 20;
    auto reference = generate_fictional_stars(model, region);
    ASSERT_TRUE(reference.error.empty()) << reference.error;
    for (const std::string prefix : {"A1b2C3d4", "7", "stars"})
    {
        region.catalog_prefix = prefix;
        auto batch = generate_fictional_stars(model, region);
        ASSERT_TRUE(batch.error.empty()) << batch.error;
        EXPECT_EQ(batch.provenance.at("catalog_prefix"), prefix);
        ASSERT_EQ(batch.stars.size(), reference.stars.size());
        for (size_t i = 0; i < batch.stars.size(); ++i)
        {
            EXPECT_EQ(batch.stars[i]->origname.substr(0, prefix.size() + 1), prefix + "-");
            EXPECT_EQ(batch.stars[i]->mass, reference.stars[i]->mass);
            EXPECT_EQ(batch.stars[i]->temperature, reference.stars[i]->temperature);
            EXPECT_EQ(batch.stars[i]->location.system_center.to_json(), reference.stars[i]->location.system_center.to_json());
            EXPECT_EQ(batch.stars[i]->fictional_space_velocity.to_json(), reference.stars[i]->fictional_space_velocity.to_json());
        }
    }
    for (const std::string prefix : {"", "ABCDEFGHI", "A-B", "A B", "A_B", "A!"})
    {
        region.catalog_prefix = prefix;
        auto batch = generate_fictional_stars(model, region);
        EXPECT_FALSE(batch.error.empty()) << prefix;
        EXPECT_TRUE(batch.stars.empty());
    }
}

TEST_F(FictionalStarsTest, RandomCatalogNumbersAvoidRenamedStarsAndSavedAliases)
{
    region.catalog_prefix = "Test1234";
    auto first = generate_fictional_stars(model, region);
    ASSERT_TRUE(first.error.empty()) << first.error;
    std::set<std::string> original_systems;
    for (const auto& star : first.stars)
        original_systems.insert(star->origname.substr(0, 15));
    const std::string first_designation = first.stars.front()->origname;
    std::string message;
    ASSERT_TRUE(first.install(message)) << message;
    region.reserved_names = fictional_reserved_names();
    EXPECT_NE(std::find(region.reserved_names.begin(), region.reserved_names.end(), first_designation),
        region.reserved_names.end());
    region.region_id = "NEXT";
    auto second = generate_fictional_stars(model, region);
    ASSERT_TRUE(second.error.empty()) << second.error;
    for (const auto& star : second.stars)
        EXPECT_FALSE(original_systems.count(star->origname.substr(0, 15)));
    ASSERT_TRUE(second.install(message)) << message;
}

TEST_F(FictionalStarsTest, InstallingPreviewRejectsCatalogAliasAssignedAfterGeneration)
{
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    Star* existing = make_star("Renamed existing star");
    existing->fictional_origin = {{"designation", batch.stars.front()->origname}};
    const int before = ncelobjs;
    std::string message;
    EXPECT_FALSE(batch.install(message));
    EXPECT_EQ(ncelobjs, before);
}

TEST_F(FictionalStarsTest, NamePoolNamesTheCenterAndTwoHundredBrightestStars)
{
    region.star_count = 1000;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    ASSERT_TRUE(batch.stars.front()->fictional_origin.contains("proper_name"));
    EXPECT_EQ(batch.stars.front()->origname.substr(0, 2), "F-");
    std::vector<std::pair<double, const Star*>> ordered;
    int named = 0;
    std::set<std::string> names;
    for (const auto& star : batch.stars)
    {
        EXPECT_TRUE(names.insert(star->name).second);
        if (star->fictional_origin.contains("proper_name")) ++named;
        if (star.get() == batch.stars.front().get()) continue;
        const double distance = (star->location.system_center-batch.stars.front()->location.system_center).magnitude();
        ordered.push_back({star->absolute_magnitude+5*log10(distance/(10*parsec)), star.get()});
    }
    EXPECT_EQ(named, 201);
    std::sort(ordered.begin(), ordered.end());
    for (size_t i = 0; i < ordered.size(); ++i)
        EXPECT_EQ(ordered[i].second->fictional_origin.contains("proper_name"), i < 200);
}

TEST_F(FictionalStarsTest, PlanetNamesUseTheFirstAvailableLowercaseHostSuffix)
{
    Star* host = static_cast<Star*>(cels[0]);
    EXPECT_EQ(next_planet_name(*host, cels), "Sun b");
    Planet* b = make_planet(host);
    strcpy(b->name, "A named world");
    b->catalog_designation = "An older host alias b";
    EXPECT_EQ(next_planet_name(*host, cels), "Sun c");
    Planet* d = make_planet(host);
    strcpy(d->name, "Sun d");
    EXPECT_EQ(next_planet_name(*host, cels), "Sun c");
    Planet* c = make_planet(host);
    strcpy(c->name, "Sun c");
    EXPECT_EQ(next_planet_name(*host, cels), "Sun e");
    Star* fictional = make_star("Minerva");
    EXPECT_EQ(next_planet_name(*fictional, cels), "Minerva b");
    b->deleted = true;
    EXPECT_EQ(next_planet_name(*host, cels), "Sun b");
}

TEST_F(FictionalStarsTest, CalibratedGalaxyAssetsKeepTheirAuthoredDimensionsAndSkyAspect)
{
    std::ifstream source("galaxies/faceon/framing.dat");
    ASSERT_TRUE(source.good());
    std::string row;
    int count = 0;
    while (std::getline(source, row))
    {
        if (row.empty() || row[0] == '#') continue;
        std::istringstream fields(row);
        std::string name;
        double canvas_w, canvas_h, left, top, width, height;
        ASSERT_TRUE(bool(fields >> std::quoted(name) >> canvas_w >> canvas_h >> left >> top >> width >> height));
        SDL_Surface* surface = IMG_Load(("galaxies/faceon/"+name).c_str());
        ASSERT_NE(surface, nullptr) << name;
        EXPECT_DOUBLE_EQ(surface->w, width) << name;
        EXPECT_DOUBLE_EQ(surface->h, height) << name;
        SDL_FreeSurface(surface);
        EXPECT_DOUBLE_EQ(canvas_w, canvas_h) << name;
        EXPECT_GE(left, 0);
        EXPECT_GE(top, 0);
        EXPECT_LE(left+width, canvas_w+1e-8);
        EXPECT_LE(top+height, canvas_h+1e-8);
        FictionalImage image;
        ASSERT_TRUE(image.load("galaxies/faceon/"+name, false));
        EXPECT_NEAR(double(image.width)/image.height, width/height, 0.01) << name;
        ++count;
    }
    EXPECT_EQ(count, 202);
}

TEST_F(FictionalStarsTest, GalacticMotionsRotateWithIndependentRadialAndVerticalComponents)
{
    region.star_count = 1500;
    region.clusters = false;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    double radial2 = 0, vertical2 = 0, rotation = 0, young2 = 0, old2 = 0;
    int count = 0, young = 0, old = 0;
    for (const auto& star : batch.stars)
    {
        ASSERT_TRUE(star->has_fictional_motion);
        ASSERT_TRUE(std::isfinite(star->proper_motion_RA));
        ASSERT_TRUE(std::isfinite(star->proper_motion_decl));
        ASSERT_TRUE(std::isfinite(star->radial_velocity));
        if (star->orbit)
        {
            auto* host = static_cast<Star*>(star->orbit->center);
            EXPECT_DOUBLE_EQ(star->fictional_space_velocity.x, host->fictional_space_velocity.x);
            EXPECT_DOUBLE_EQ(star->fictional_space_velocity.y, host->fictional_space_velocity.y);
            EXPECT_DOUBLE_EQ(star->fictional_space_velocity.z, host->fictional_space_velocity.z);
            continue;
        }
        Point p;
        p.from_json(star->fictional_origin.at("disk_position_ly"));
        const double r = hypot(p.x, p.z);
        const Point v = star->fictional_space_velocity;
        const double vr = (p.x*v.x+p.z*v.z)/r;
        rotation += (-p.z*v.x+p.x*v.z)/r;
        radial2 += vr*vr;
        vertical2 += v.y*v.y;
        const double age = star->fictional_origin.at("age_gyr");
        if (age < 0.5) { young2 += vr*vr+v.y*v.y; ++young; }
        if (age > 5) { old2 += vr*vr+v.y*v.y; ++old; }
        ++count;
    }
    ASSERT_GT(count, 500);
    EXPECT_GT(rotation/count, 150000);
    EXPECT_LT(rotation/count, 250000);
    EXPECT_GT(sqrt(radial2/count), 10000);
    EXPECT_GT(sqrt(vertical2/count), 5000);
    ASSERT_GT(young, 10);
    ASSERT_GT(old, 10);
    EXPECT_GT(old2/old, young2/young*2);
}

TEST_F(FictionalStarsTest, CartesianMotionUsesFullSightlineAndSurvivesSavingAtAnotherDate)
{
    region.star_count = 1;
    auto batch = generate_fictional_stars(model, region);
    Star& star = *batch.stars.front();
    const Point original = star.location.system_center;
    const Point velocity = star.fictional_space_velocity;
    const double t0 = J2000_TIME_T+(star.epoch-J2000)*oneday;
    const double elapsed = 100*oneyear;
    const Point ray = original+model.origin_mly*(1e6*light_year);
    EXPECT_NEAR(star.distance/ray.magnitude(), 1, 1e-14);
    const Point east(-cos(star.right_ascension), 0, -sin(star.right_ascension));
    const double projected = east.x*velocity.x+east.y*velocity.y+east.z*velocity.z;
    EXPECT_NEAR(star.proper_motion_RA*star.distance*cos(star.declination), projected, 1e-8);
    star.update_location(t0+elapsed);
    EXPECT_NEAR((star.location.system_center-(original+velocity*elapsed)).magnitude(), 0, 1e6);
    const json record = star.to_json();
    Star restored;
    ASSERT_TRUE(restored.from_json(record));
    ASSERT_TRUE(restored.has_fictional_motion);
    restored.update_location(t0-elapsed);
    EXPECT_NEAR((restored.location.system_center-(original-velocity*elapsed)).magnitude(), 0, 1e6);
    restored.update_location(t0);
    EXPECT_NEAR(restored.location.system_center.distance_to(original), 0, 1e6);
    EXPECT_EQ(restored.fictional_origin.at("motion"), star.fictional_origin.at("motion"));
    EXPECT_NEAR(restored.proper_motion_RA, star.proper_motion_RA, 1e-30);
    EXPECT_NEAR(restored.proper_motion_decl, star.proper_motion_decl, 1e-30);
}

TEST_F(FictionalStarsTest, SpheroidalPopulationsHaveDispersionDominatedMotions)
{
    model.spheroid = true;
    region.star_count = 1000;
    region.clusters = false;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    Point sum;
    double speed2 = 0;
    int count = 0;
    for (const auto& star : batch.stars)
    {
        if (star->orbit) continue;
        sum = sum+star->fictional_space_velocity;
        speed2 += star->fictional_space_velocity.squared_magnitude();
        ++count;
    }
    EXPECT_LT(sum.magnitude()/count, sqrt(speed2/count)*0.2);
    EXPECT_GT(sqrt(speed2/count), 100000);
}

TEST_F(FictionalStarsTest, LegacyGeneratedSystemsAcquireRepeatableSharedMotionsOnLoad)
{
    auto batch = generate_fictional_stars(model, region);
    Star* companion = nullptr;
    for (const auto& star : batch.stars)
        if (star->orbit) { companion = star.get(); break; }
    ASSERT_NE(companion, nullptr);
    auto legacy = [](Star& star)
    {
        json value = star.to_json();
        value["fictional_origin"].erase("motion");
        value["proper_motion_RA"] = value["proper_motion_decl"] = value["radial_velocity"] = 0;
        return value;
    };
    Star root, member, repeat;
    ASSERT_TRUE(root.from_json(legacy(*static_cast<Star*>(companion->orbit->center))));
    ASSERT_TRUE(member.from_json(legacy(*companion)));
    ASSERT_TRUE(repeat.from_json(legacy(*companion)));
    EXPECT_TRUE(root.has_fictional_motion);
    EXPECT_TRUE(member.has_fictional_motion);
    EXPECT_EQ(root.fictional_space_velocity.to_json(), member.fictional_space_velocity.to_json());
    EXPECT_EQ(repeat.fictional_origin.at("motion"), member.fictional_origin.at("motion"));
}

TEST_F(FictionalStarsTest, WhiteDwarfCoolingAndAtmospheresProducePublishedColorDiversity)
{
    std::mt19937_64 random(7519);
    int blue = 0, orange = 0, pink = 0, green = 0, yellow = 0, helium = 0;
    constexpr int count = 12000;
    for (int i = 0; i < count; ++i)
    {
        Star star;
        const double age = 1+10*double(random() >> 11)*0x1.0p-53;
        generate_fictional_white_dwarf(star, age, random);
        ASSERT_TRUE(star.is_white_dwarf());
        const auto& profile = star.fictional_origin.at("white_dwarf_atmosphere");
        EXPECT_LT(profile.at("cooling_age_gyr").get<double>(), age);
        if (profile.at("composition") == "helium") ++helium;
        Color linear;
        std::string source;
        ASSERT_TRUE(star.resolve_wd_color(linear, &source)) << star.spectral_type << " " << star.temperature;
        const RGB3 rgb = wd_srgb_from_linear(linear);
        if (rgb.b > rgb.r*1.03) ++blue;
        if (rgb.r > rgb.b*1.3 && rgb.r > rgb.g*1.1) ++orange;
        if (rgb.r > rgb.g*1.1 && rgb.b > rgb.g*1.05) ++pink;
        if (rgb.g > rgb.r*1.05 && rgb.g > rgb.b*1.05) ++green;
        if (rgb.r >= rgb.g*0.95 && rgb.r < rgb.g*1.1 && rgb.g > rgb.b*1.1) ++yellow;
        EXPECT_GT(star.absolute_magnitude, 5);
        EXPECT_GT(star.volumetric_mean_radius, 0);
        EXPECT_TRUE(star.WD.empty());
        EXPECT_TRUE(star.gaia_wd_name.empty());
        if (profile.contains("srgb"))
        {
            Star restored;
            ASSERT_TRUE(restored.from_json(star.to_json()));
            Color saved_color;
            ASSERT_TRUE(restored.resolve_wd_color(saved_color));
            EXPECT_EQ(wd_srgb_from_linear(saved_color).r, rgb.r);
            EXPECT_EQ(wd_srgb_from_linear(saved_color).g, rgb.g);
            EXPECT_EQ(wd_srgb_from_linear(saved_color).b, rgb.b);
            restored.temperature += 2000;
            EXPECT_FALSE(restored.resolve_wd_color(saved_color));
        }
    }
    std::cout << "Generated WD colors: blue=" << blue << " orange=" << orange << " pink=" << pink
        << " green=" << green << " yellow=" << yellow << " helium=" << helium << std::endl;
    EXPECT_GT(blue, count/2);
    EXPECT_GT(orange, 50);
    EXPECT_GT(pink, 5);
    EXPECT_GT(green, 0);
    EXPECT_GT(yellow, 5);
    EXPECT_GT(helium, count/10);
}

TEST_F(FictionalStarsTest, RegionWhiteDwarfsRetainAtmosphereTemplatesAndPhysicalLuminosity)
{
    region.star_count = 10000;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    int count = 0, warm = 0, peculiar = 0;
    for (const auto& star : batch.stars)
    {
        if (!star->is_white_dwarf()) continue;
        ++count;
        ASSERT_TRUE(star->fictional_origin.contains("white_dwarf_atmosphere"));
        Color color;
        EXPECT_TRUE(star->resolve_wd_color(color));
        const RGB3 rgb = wd_srgb_from_linear(color);
        if (rgb.r > rgb.b*1.1) ++warm;
        if (star->fictional_origin.at("white_dwarf_atmosphere").contains("srgb")) ++peculiar;
        const double luminosity = pow(star->volumetric_mean_radius/solar_radius, 2)*pow(star->temperature/sun_temp, 4);
        EXPECT_NEAR(star->absolute_magnitude, 4.74-2.5*log10(luminosity)-Star::bolometric_correction(star->temperature), 1e-9);
        Star restored;
        EXPECT_TRUE(restored.from_json(star->to_json()));
        EXPECT_EQ(restored.fictional_origin.at("white_dwarf_atmosphere"), star->fictional_origin.at("white_dwarf_atmosphere"));
    }
    std::cout << "Region WD sample: total=" << count << " warm=" << warm << " peculiar=" << peculiar << std::endl;
    EXPECT_GT(count, 10);
    EXPECT_GT(warm, 0);
}

TEST(FictionalPlanetOrientationTest, ClusterWeightsRetrogradeTailAndFlatEquinoxes)
{
    std::mt19937_64 random(7519), repeat(7519);
    Planet planet, repeated;
    constexpr int samples = 100000;
    int aligned = 0, moderate = 0, reversed = 0, sideways = 0, retrograde = 0;
    std::array<int, 12> equinox_bins{};
    for (int i = 0; i < samples; ++i)
    {
        generate_fictional_planet_orientation(planet, random);
        generate_fictional_planet_orientation(repeated, repeat);
        EXPECT_EQ(planet.obliquity, repeated.obliquity);
        EXPECT_EQ(planet.equinox, repeated.equinox);
        ASSERT_GE(planet.obliquity, 0);
        ASSERT_LE(planet.obliquity, _pi);
        ASSERT_GE(planet.equinox, 0);
        ASSERT_LT(planet.equinox, 2 * _pi);
        const double degrees = planet.obliquity * fiftyseven;
        aligned += degrees < 10;
        moderate += degrees >= 15 && degrees <= 35;
        reversed += degrees > 170;
        sideways += degrees >= 60 && degrees <= 120;
        retrograde += degrees > 90;
        ++equinox_bins[int(planet.equinox / (2 * _pi) * equinox_bins.size())];
    }
    // Include the uniform component's contribution to each interval.
    EXPECT_NEAR(double(aligned) / samples, .25694, .012);
    EXPECT_NEAR(double(moderate) / samples, .50768, .015);
    EXPECT_NEAR(double(reversed) / samples, .13194, .010);
    EXPECT_NEAR(double(sideways) / samples, .04167, .006);
    EXPECT_NEAR(double(retrograde) / samples, .1875, .012);
    for (int count : equinox_bins) EXPECT_NEAR(count, samples / 12.0, 600);
}

TEST_F(FictionalStarsTest, GeneratedPlanetPolesMatchTheirAnglesAndSurviveSerialization)
{
    region.planetary_systems = true;
    region.star_count = 100;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    int checked = 0;
    for (const auto& planet : batch.worlds)
    {
        if (planet->typeclass() != class_planet) continue;
        const Point spin = rotate3D(yaxis, center, planet->location.equatorial_plane.v, -planet->location.equatorial_plane.a);
        const Point orbit = rotate3D(yaxis, center, planet->location.orbital_plane.v, -planet->location.orbital_plane.a);
        const double cosine = (spin.x * orbit.x + spin.y * orbit.y + spin.z * orbit.z)
            / (spin.magnitude() * orbit.magnitude());
        EXPECT_NEAR(acos(std::clamp(cosine, -1.0, 1.0)), planet->obliquity, 1e-7);
        EXPECT_GT(planet->equinox, 0);
        Planet restored;
        const json saved = Serialization::output_record(planet->to_json());
        ASSERT_TRUE(restored.from_json(Serialization::expand_output_record(saved)));
        EXPECT_NEAR(restored.obliquity, planet->obliquity, 1e-12);
        EXPECT_NEAR(restored.equinox, planet->equinox, 1e-12);
        ++checked;
    }
    EXPECT_GT(checked, 0);
}

TEST_F(FictionalStarsTest, PlanetarySystemsHaveSafeSpacingMoonsAndRoundTripHostStatistics)
{
    region.planetary_systems = true;
    region.add_moons = true;
    region.star_count = 200;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_TRUE(batch.error.empty()) << batch.error;
    EXPECT_GT(batch.planet_hosts, 0);
    EXPECT_LE(batch.planet_hosts, int(std::lround(region.star_count * .333)));
    EXPECT_GE(batch.planets, 3 * batch.planet_hosts);
    EXPECT_LE(batch.planets, 10 * batch.planet_hosts);
    EXPECT_GT(batch.moons, 0);
    std::map<Star*, std::vector<Planet*>> systems;
    for (const auto& world : batch.worlds)
    {
        ASSERT_NE(world->orbit, nullptr);
        ASSERT_TRUE(world->user_added);
        EXPECT_GT(world->mass, 0);
        EXPECT_GT(world->volumetric_mean_radius, 0);
        EXPECT_GT(world->sidereal_rotational_period, 0);
        if (world->typeclass() == class_planet)
        {
            auto* host = static_cast<Star*>(world->orbit->center);
            systems[host].push_back(world.get());
            EXPECT_LT(world->orbit->eccentricity, 0.021);
            EXPECT_LE(world->orbit->inclination, 2*fiftyseventh);
            EXPECT_GT(world->orbit->semimajor_axis*(1-world->orbit->eccentricity), host->volumetric_mean_radius*7);
        }
        else
        {
            auto* moon = static_cast<Moon*>(world.get());
            auto* parent = static_cast<Planet*>(world->orbit->center);
            EXPECT_GE(world->orbit->semimajor_axis*(1-world->orbit->eccentricity), moon->minimum_safe_pericenter()/1.1);
            EXPECT_LE(world->orbit->semimajor_axis*(1+world->orbit->eccentricity), 0.3*parent->Hill_sphere_radius());
        }
    }
    for (const auto& entry : systems)
    {
        const auto& planets = entry.second;
        EXPECT_GE(planets.size(), 3u);
        EXPECT_LE(planets.size(), 10u);
        if (entry.first->multisys)
        {
            EXPECT_LE(entry.first->multisys->num_members(), 2);
            for (const auto& companion : batch.stars)
            {
                if (companion.get() == entry.first || companion->multisys != entry.first->multisys) continue;
                const Orbit* binary = companion->orbit ? companion->orbit : entry.first->orbit;
                ASSERT_NE(binary, nullptr);
                const double limit = 0.05*binary->semimajor_axis*(1-binary->eccentricity)
                    *std::cbrt(entry.first->mass/(entry.first->mass+companion->mass));
                for (const Planet* planet : planets)
                    EXPECT_LE(planet->orbit->semimajor_axis*(1+planet->orbit->eccentricity), limit);
            }
        }
        for (size_t i = 1; i < planets.size(); ++i)
        {
            const Planet& inner = *planets[i-1], &outer = *planets[i];
            const double hill = (inner.orbit->semimajor_axis+outer.orbit->semimajor_axis)*0.5
                *std::cbrt((inner.mass+outer.mass)/(3*entry.first->mass));
            EXPECT_GT(outer.orbit->semimajor_axis*(1-outer.orbit->eccentricity)
                -inner.orbit->semimajor_axis*(1+inner.orbit->eccentricity), 16*hill);
        }
    }
    auto repeated = generate_fictional_stars(model, region);
    ASSERT_EQ(repeated.worlds.size(), batch.worlds.size());
    for (size_t i = 0; i < batch.worlds.size(); ++i)
        EXPECT_EQ(repeated.worlds[i]->to_json(), batch.worlds[i]->to_json()) << i;
    EXPECT_EQ(ncelobjs, 1);
    const int expected = 1+int(batch.stars.size()+batch.worlds.size());
    std::string message;
    ASSERT_TRUE(batch.install(message)) << message;
    EXPECT_EQ(ncelobjs, expected);
    for (const auto& entry : systems)
    {
        EXPECT_EQ(entry.first->has_planets, int(entry.second.size()));
        EXPECT_EQ(entry.first->pl_indices.size(), entry.second.size());
        const int hz = std::count_if(entry.second.begin(), entry.second.end(), [](Planet* p) { return p->is_in_con_HZ(); });
        EXPECT_EQ(entry.first->has_hz_planets, hz);
    }
    const auto path = temporary/"planetary_universe.json";
    {
        std::fstream output(path, std::ios::out);
        ASSERT_TRUE(Serialization::save_all(output, cels, true));
    }
    std::fstream input(path, std::ios::in);
    ASSERT_TRUE(Serialization::load_all(input, cels, MAX_CELOBJS));
    EXPECT_EQ(ncelobjs, expected);
    for (const auto& entry : systems)
    {
        EXPECT_EQ(entry.first->has_planets, int(entry.second.size()));
        const int hz = std::count_if(entry.second.begin(), entry.second.end(), [](Planet* p) { return p->is_in_con_HZ(); });
        EXPECT_EQ(entry.first->has_hz_planets, hz);
        for (Planet* planet : entry.second)
        {
            EXPECT_EQ(planet->orbit->center, entry.first);
            EXPECT_TRUE(planet->lock_system_plane);
        }
    }
}

TEST_F(FictionalStarsTest, PlanetaryBatchCapacityAndInvalidWorldsCannotPartiallyInstall)
{
    region.planetary_systems = true;
    region.star_count = 30;
    auto batch = generate_fictional_stars(model, region);
    ASSERT_FALSE(batch.worlds.empty());
    const int saved_count = ncelobjs;
    ncelobjs = MAX_CELOBJS-int(batch.stars.size())-1;
    std::string message;
    EXPECT_FALSE(batch.install(message));
    ncelobjs = saved_count;
    EXPECT_FALSE(batch.stars.empty());
    EXPECT_FALSE(batch.worlds.empty());
    batch.worlds.front()->mass = NAN;
    EXPECT_FALSE(batch.install(message));
    EXPECT_EQ(ncelobjs, saved_count);
}

TEST(FictionalRegionDefaultsTest, PlanetsAreEnabledAndMoonsAreDisabled)
{
    FictionalRegion configuration;
    EXPECT_TRUE(configuration.planetary_systems);
    EXPECT_FALSE(configuration.add_moons);
}

TEST_F(FictionalStarsTest, MoonOptionLeavesThePlanetPopulationUnchanged)
{
    region.star_count = 100;
    region.planetary_systems = true;
    auto planets_only = generate_fictional_stars(model, region);
    ASSERT_TRUE(planets_only.error.empty()) << planets_only.error;
    ASSERT_GT(planets_only.planets, 0);
    EXPECT_EQ(planets_only.moons, 0);
    EXPECT_EQ(planets_only.worlds.size(), size_t(planets_only.planets));
    std::vector<json> planets;
    for (const auto& world : planets_only.worlds)
    {
        ASSERT_EQ(world->typeclass(), class_planet);
        planets.push_back(world->to_json());
    }
    region.add_moons = true;
    auto with_moons = generate_fictional_stars(model, region);
    ASSERT_TRUE(with_moons.error.empty()) << with_moons.error;
    EXPECT_EQ(with_moons.planet_hosts, planets_only.planet_hosts);
    EXPECT_EQ(with_moons.planets, planets_only.planets);
    EXPECT_GT(with_moons.moons, 0);
    size_t index = 0;
    for (const auto& world : with_moons.worlds)
    {
        if (world->typeclass() != class_planet) continue;
        ASSERT_LT(index, planets.size());
        EXPECT_EQ(world->to_json(), planets[index++]);
    }
    EXPECT_EQ(index, planets.size());
    region.planetary_systems = false;
    auto stars_only = generate_fictional_stars(model, region);
    ASSERT_TRUE(stars_only.error.empty()) << stars_only.error;
    EXPECT_TRUE(stars_only.worlds.empty());
    EXPECT_EQ(stars_only.planets, 0);
    EXPECT_EQ(stars_only.moons, 0);
}

TEST_F(FictionalStarsTest, PlanetaryHostSelectionAlwaysIncludesTheCenterStar)
{
    struct Sample
    {
        int count;
        uint64_t seed;
        int subtype;
    };
    for (const auto sample : {Sample{1, 1, 0}, Sample{2, 7519, 7}, Sample{30, 42, 14}, Sample{100, 123, 6}})
    {
        region.star_count = sample.count;
        region.seed = sample.seed;
        region.center_subtype = sample.subtype;
        region.planetary_systems = true;
        auto batch = generate_fictional_stars(model, region);
        ASSERT_TRUE(batch.error.empty()) << batch.error;
        ASSERT_FALSE(batch.stars.empty());
        const Star* anchor = batch.stars.front().get();
        ASSERT_TRUE(anchor->fictional_origin.at("anchor").get<bool>());
        ASSERT_FALSE(batch.worlds.empty());
        EXPECT_EQ(batch.worlds.front()->orbit->center, anchor);
        int planets = 0;
        for (const auto& world : batch.worlds)
        {
            if (world->typeclass() != class_planet || world->orbit->center != anchor) continue;
            ++planets;
            EXPECT_LE(world->orbit->semimajor_axis * (1 + world->orbit->eccentricity), 500 * AU);
            EXPECT_GT(world->orbit->semimajor_axis * (1 - world->orbit->eccentricity), anchor->volumetric_mean_radius * 7);
        }
        EXPECT_GE(planets, 3);
        EXPECT_LE(planets, 10);
        EXPECT_GE(batch.planet_hosts, 1);
        EXPECT_LE(batch.planet_hosts, std::max(1, int(std::lround(sample.count * .333))));
    }
}

TEST_F(FictionalStarsTest, PopulationPreviewDefersPlanetClimateAndKeepsOrbitsWhenAddingMoons)
{
    region.star_count = 12;
    region.planetary_systems = true;
    auto preview = generate_fictional_stars(model, region, nullptr, nullptr, true);
    ASSERT_TRUE(preview.error.empty()) << preview.error;
    ASSERT_FALSE(preview.worlds.empty());
    region.add_moons = true;
    auto with_moons = generate_fictional_stars(model, region, nullptr, nullptr, true);
    ASSERT_TRUE(with_moons.error.empty()) << with_moons.error;
    ASSERT_EQ(preview.planets, with_moons.planets);
    size_t index = 0;
    for (const auto& eager : with_moons.worlds)
    {
        if (eager->typeclass() != class_planet) continue;
        ASSERT_LT(index, preview.worlds.size());
        auto& deferred = *preview.worlds[index++];
        ASSERT_TRUE(deferred.environment_pending);
        ASSERT_EQ(deferred.to_json().at("environment_pending"), true);
        EXPECT_STREQ(deferred.name, eager->name);
        EXPECT_DOUBLE_EQ(deferred.orbit->semimajor_axis, eager->orbit->semimajor_axis);
        deferred.ensure_environment();
        EXPECT_FALSE(deferred.environment_pending);
        EXPECT_DOUBLE_EQ(deferred.mass, eager->mass);
        EXPECT_DOUBLE_EQ(deferred.get_surface_pressure(), eager->get_surface_pressure());
    }
    EXPECT_EQ(index, preview.worlds.size());
}

TEST_F(FictionalStarsTest, RotatingAGalaxyRotatesEveryGeneratedSystemWithoutChangingItsPopulation)
{
    region.star_count = 128;
    auto original = generate_fictional_stars(model, region);
    ASSERT_TRUE(original.error.empty()) << original.error;
    // Rotate the disk frame by ninety degrees around its height axis.
    model.east = Point(0, 0, 1);
    model.south = Point(-1, 0, 0);
    auto rotated = generate_fictional_stars(model, region);
    ASSERT_TRUE(rotated.error.empty()) << rotated.error;
    ASSERT_EQ(original.stars.size(), rotated.stars.size());
    for (size_t i = 0; i < original.stars.size(); ++i)
    {
        const auto& before = original.stars[i];
        const auto& after = rotated.stars[i];
        SCOPED_TRACE(before->origname);
        EXPECT_EQ(after->origname, before->origname);
        EXPECT_DOUBLE_EQ(after->mass, before->mass);
        EXPECT_DOUBLE_EQ(after->temperature, before->temperature);
        const Point first = before->location.system_center, second = after->location.system_center;
        EXPECT_NEAR(second.x, -first.z, .00001 * light_year);
        EXPECT_NEAR(second.y, first.y, .00001 * light_year);
        EXPECT_NEAR(second.z, first.x, .00001 * light_year);
    }
}
