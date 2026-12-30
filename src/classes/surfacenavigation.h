#ifndef ALIENORUM_SURFACE_NAVIGATION_H
#define ALIENORUM_SURFACE_NAVIGATION_H

#include "planet.h"
#include "surfacebiomes.h"
#include <memory>
#include <optional>
#include <tuple>

namespace alienorum
{
    struct SurfaceRelief
    {
        double elevation = 0, depth = 0;
        bool water = false, mapped = false;
    };
    SurfaceRelief surface_relief(Planet& world, double latitude, double longitude);

    class LocalSurfaceTile;
    class VegetationHabitat;
    double vegetation_cover_fraction(const RGB3& ground, const RGB3& foliage);

    // One material interpretation for horizon painting, scenery, and navigation.
    class SurfaceSampler
    {
        Planet *planet;
        Map *map;
        SurfaceBiomes &field;
        double radius, strength, bound;
        bool favorable, biomes, ocean, water;
        LocalSurfaceTile* local_tile = nullptr;
        std::shared_ptr<const VegetationHabitat> vegetation_habitat;
        double vegetation_freezing = 273.15, vegetation_boiling = 373.15;
        std::optional<bool> frame_surface_life, frame_land_plants;
        bool measured_shore = false;
        double shore_latitude = 0, shore_longitude = 0;
        std::optional<RGB3> dry_swatch, wet_swatch;
        std::pair<RGB3, SurfaceMaterial> texture_info(double latitude, double longitude);
        std::pair<RGB3, SurfaceMaterial> measured_info(double latitude, double longitude, bool in_basin);
        RGB3 shore_swatch(bool in_basin);

        public:
        struct Sample
        {
            RGB3 color;
            SurfaceMaterial material = SurfaceMaterial::unknown;
            bool water = false, vegetation = false;
        };
        struct WaterPatch
        {
            using Key = std::tuple<Map*, unsigned int, Planet*, double, double, bool, bool, bool, bool, int, int, int, int, bool, bool>;
            Key key;
            double latitude = 0, longitude = 0;
            bool attempted = false, uniform = false, value = false;
        };
        SurfaceSampler(Planet *body, Map *surface, SurfaceBiomes &noise, double world_radius, double displacement);
        void capture_life_rules();
        void use_measured_shore(double latitude, double longitude);
        bool has_measured_shore() const { return measured_shore; }
        bool shore_dry_within_cap(double latitude, double longitude, double angle) const;
        bool shore_basin_within_cap(double latitude, double longitude, double angle) const;
        bool surface_life_allowed() const;
        bool land_plants_allowed() const;
        void use_local_tile(LocalSurfaceTile& tile) { local_tile = &tile; }
        std::pair<RGB3, SurfaceMaterial> info(double latitude, double longitude);
        Sample sample(double latitude, double longitude);
        bool uniform_sample(double latitude, double longitude, double angle, Sample& result);
        RGB3 color_at(double latitude, double longitude) { return info(latitude, longitude).first; }
        bool vegetation_color(const RGB3 &sample) const;
        bool vegetation_at(double latitude, double longitude);
        double vegetation_density_at(double latitude, double longitude);
        bool tree_site_at(double latitude, double longitude);
        double tree_density_at(double latitude, double longitude);
        TreeAppearance tree_appearance_at(double latitude, double longitude, const std::vector<LocalClimate>& recent_climates);
        bool water_sample(const std::pair<RGB3, SurfaceMaterial>& sample) const;
        bool water_at(double latitude, double longitude);
        double basin_elevation() const;
        double skyline_elevation(double latitude, double longitude);
        bool basin_at(double latitude, double longitude, std::pair<RGB3, SurfaceMaterial>* sampled = nullptr);
        bool water_at(double latitude, double longitude, WaterPatch& patch, bool include_frozen_basins = false);
        bool base_water(unsigned long column, unsigned long row) const;
        bool water_favorable() const { return favorable; }
        bool has_biomes() const { return biomes; }
        bool has_surface_water() const { return water; }
        bool ocean_world() const { return ocean; }
        double world_radius() const { return radius; }
        double displacement_bound() const { return biomes ? bound * radius : 0; }
        Map *surface_map() const { return map; }
    };

    struct ShoreLocation
    {
        bool found = false;
        double latitude = 0, longitude = 0;
        double water_latitude = 0, water_longitude = 0;
        double distance = 0, score = 0;
    };

    ShoreLocation find_nearest_shore(SurfaceSampler &surface, double latitude, double longitude, double facing);
}

#endif
