
#ifndef _Planet
#define _Planet

#include "celestial.h"
#include "climate.h"
#include "vegetation.h"
#include "planttexture.h"
#include <functional>
#include <mutex>
#include <memory>
#include <random>
#include <future>
#include <optional>

// Not sure about this number at all.
#define phase_exponent 1.319507911

namespace alienorum
{
    class Star;
    class Moon;
    struct PressureHaze;
    struct AtmosphericSample
    {
        double pressure_pa, temperature_k;
    };

    enum class PlanetMeasurement
    {
        unknown, observed, minimum, estimated
    };

    // Includes planets, minor planets, asteroids, KBOs.
    class Planet : public CelestialObject
    {
        public:
        // Imported bump range and midpoint elevation, in metres; absent range uses the estimate.
        double bump_height = NAN;
        double bump_offset = 0;
        double albedo = 0;
        double bond_albedo = NAN;
        bool bump_has_bathymetry = false;
        json giant_color_model = nullptr;
        // Rebuilt from each generated texture; no catalog photometry is replaced.
        Color generated_texture_color;
        double generated_texture_bv = NAN;
        bool estimate_cool_giant_color();
        bool has_spectral_giant_color() const;
        double reflected_vr_color() const;
        PressureHaze pressure_scattering(bool enabled = true, double* column_height_m = nullptr, const AtmosphericSample* local = nullptr);
        // Saved worlds retain authored parameters during procedural rendering.
        bool preserve_loaded_parameters = false;
        bool rendering_saved_parameters = false;
        bool temperature_supplied = false;
        bool fictional_world = false;
        double inferred_mean_temperature = NAN;
        double estimated_rotation_period = 0;
        bool has_estimated_rotation() const
        {
            return estimated_rotation_period > 0 && sidereal_rotational_period == estimated_rotation_period;
        }
        double tidal_k2_over_q = NAN;
        double cached_tidal_flux = NAN;
        std::shared_ptr<LocalClimate> cloud_climate_snapshot;
        std::shared_ptr<LocalClimate> conditions_cache;
        std::vector<double> conditions_cache_key;
        std::shared_ptr<const IceSeason> ice_season_cache;
        std::shared_future<std::shared_ptr<const IceSeason>> ice_season_pending;
        std::vector<double> ice_season_inputs, ice_pending_inputs;
        void prepare_surface_ice(LocalClimate& climate, const ThermalOrbit& orbit, double reference, double air_capacity);
        double cloud_epoch = NAN;
        uint32_t weather_revision = 0;
        double ocean_salinity_g_kg = NAN;
        std::optional<bool> has_sim_life;
        std::optional<bool> has_life, has_plants;
        double host_luminosity_class_duration_gyr() const;
        double land_plant_threshold_gyr() const;
        bool simulated_land_plants_allowed() const;
        bool resolve_sim_life(bool randomize_choice = false);
        double surface_life_probability();
        bool simulated_surface_life_allowed() const;
        json ocean_chemistry();
        void update_surface_phase(double latitude, double longitude);
        static void update_surface_phases();
        std::mutex saved_render_mutex;
        PlanetMeasurement mass_evidence = PlanetMeasurement::unknown;
        PlanetMeasurement radius_evidence = PlanetMeasurement::unknown;
        bool radius_estimate_supplied = false;
        double mass_error_upper = NAN, mass_error_lower = NAN;
        double radius_error_upper = NAN, radius_error_lower = NAN;
        json classification_evidence = nullptr;
        double msini = 0;
        bool transiting = false;
        // Published asymmetric inclination errors, in radians.
        double inclination_error_upper = NAN, inclination_error_lower = NAN;

        // Null means the body genuinely has no atmosphere, which is what the three former
        // members (surface_pressure, atmospheric_tau, atmospheric_particulates) used to say by
        // holding zero. The accessors below preserve that reading for the many sites that only
        // want the number, so they do not each have to null-check.
        Atmosphere *atm = nullptr;

        bool has_seasonal_pressure() const { return atm && !atm->seasonal_pressure.samples.empty(); }
        double get_surface_pressure(double julian_date = NAN) const
        {
            return has_seasonal_pressure() ? seasonal_surface_pressure(julian_date) : atm ? atm->surface_pressure : 0;
        }
        // Heights are metres above the reference pressure level, including negative dry basins.
        double exposed_elevation(double latitude, double longitude);
        AtmosphericSample atmosphere_at_height(double metres);
        AtmosphericSample observer_atmosphere(double eye_height);
        double seasonal_surface_pressure(double julian_date) const;
        bool set_surface_pressure_reference(double pressure_pa);
        double get_atmospheric_tau();                                                     // How well the atmosphere absorbs thermal infrared. Thickness dependent.
        double get_particulates() const { return atm ? atm->particulates : 0; }           // Colorimetric: how much of the sky color repeats the surface color vs. Rayleigh scattering.

        // Creates the Atmosphere on first use. Note it default-constructs, so surface_pressure
        // starts at oneatm rather than zero -- callers are expected to set what they mean.
        Atmosphere* ensure_atmosphere() { if (!atm) atm = new Atmosphere(this); return atm; }

        // Extra opposition brightening, in magnitudes, over and above what phase_brightness()
        // already gives the body from its own surface type. Zero -- the value every world saved
        // so far carries -- means "no extra", not "no surge". Give it a positive value for a
        // surface that backscatters unusually hard: fresh, porous, deeply shadowed frost of the
        // Enceladus sort, whose last two degrees before opposition are worth most of a magnitude
        // on their own.
        double opposition_surge = 0;
        double amt_lit = 0;                                 // Geometric: the fraction of the disc we see lit, 1 at full and 0 at new.
        double J2 = 0;
        double ring_radius = 0;
        double ring_inner_radius = 0;
        double ring_mean_opacity = 0;
        bool ring_status_known = false;
        int asteroid_no = 0;                                // Zero if major planet or moon.
        bool lock_type = false;
        std::string surface_map_url;
        std::string cloud_map_url;
        std::string catalog_designation;
        bool catalog_candidate = false;
        std::string display_designation;
        bool static_clouds = true;
        int vegetation_r=0, vegetation_g=0, vegetation_b=0;
        void ensure_vegetation_color();
        void generate_vegetation_palette(std::mt19937& palette_rng);
        double veg_min_temp = 278, veg_max_temp = 310;
        double plant_trunk_height = 0, plant_trunk_width = 0, plant_crown_size = 0, plant_crown_oblateness = 0;
        json plant_crown_texture = nullptr;
        PlantCrownTexture crown_texture_parameters() const;
        float has_water = 0;
        bool has_water_supplied = false;
        json surface_water_model = nullptr;
        json surface_geology = nullptr;
        bool raincheck = false;

        bool environment_pending = false;
        void ensure_environment();
        void setup_atm_ring_props(bool infer_rotation = false);
        void apply_cosmic_shoreline(bool refresh_inferred_rotation);
        void apply_cosmic_shoreline();
        bool estimate_surface_water(bool replace_supplied = false, const std::vector<double>& heights = {});
        bool estimate_habitability();
        void set_color_from_type(bool HZ);
        std::vector<std::unique_ptr<Moon>> generate_fictional_moons(std::mt19937_64& random);
        bool has_fictional_origin() const;
        void classify();
        void classify(bool HZ, bool mass_and_rad_known = false, bool color_known = false);
                                                            // set the type, e.g. for exoplanets
        LocalClimate local_climate(double julian_date = NAN);
        double est_local_temp(double lat, double lon);
        bool has_supplied_mean_temperature() const;
        LocalClimate current_local_climate(bool include_supplied = false, double sample_epoch = NAN);
        std::vector<LocalClimate> vegetation_seasons();
        double surface_temperature_at(double latitude, double longitude);
        double est_current_local_temp(double lat, double lon, bool live_surface = false);
        void sample_current_local_temperatures(float* samples, int width, int height);
        void set_explicit_mass(double value);
        void set_explicit_radius(double value);
        void set_bump_height(double value);
        void estimate_radius();                             // if mass known
        void estimate_rotation();                           // if not known, e.g. exoplanets
        double rotational_oblateness() const;
        double viewer_reflectance_magnitude(CelestialLocation seen_from, double phase = -1, double sourceabsmagn = -1e9, double sourcedist = 0);
        double phase_brightness(double alpha);              // Fraction of the body's opposition brightness left at phase angle alpha (radians).
        double phase_slope_parameter();                     // The IAU G, governing how fast a regolith world dims off opposition.
        double cloud_deck_fraction();                       // 0 for bare ground, 1 for a world we only ever see the top of the weather of.
        static constexpr double jovian_geometric_albedo = 0.5;
        void set_geometric_albedo(double value);
        void estimate_albedo();                             // if radius and abs mag known
        void estimate_albedo_and_absmagn();                 // if not known, e.g. exoplanets
        void update_location(double tmnow);                 // Only applicable if we have an orbit; otherwise just return.
        void sync_host_statistics();
        void refresh_host_statistics_if_changed();
        static void rebuild_host_statistics();
        static void mark_host_statistics_dirty(CelestialObject* object);
        static void reconcile_host_statistics();
        bool counts_for_host_statistics() const;
        double est_bolometric_flux(double t_eff = 0);
        double estimate_bond_albedo();                      // for want of an actual parameter.
        double equilibrium_temperature();
        double tidal_heat_flux() const;                     // W/m^2, averaged over the surface.
        double effective_radiating_temperature();
        double estimate_surface_temperature();
        double condense_atmosphere(double equilibrium_k, double surface_k);
        double temperature_at_pressure(double pressure_pa);  // Same greenhouse formula, at an arbitrary reference level.
        bool set_habitable_orbit();
        bool is_in_con_HZ();                                // Conservative 1D HZ, using orbit-averaged stellar flux.
        bool has_approximate_HZ();                          // Evolved host or spectrum outside the climate calibration.
        double estimate_bump_scale();
        double estimate_scale_height();                     // meters; 0 if airless
        void refresh_host_display_designation();
        void incline_exo_orbit(double sys_solincl, double sys_solnode);
        double atmospheric_refraction(double altitiude);
        double surface_air_gradient_k_m = NAN; // Estimated when absent; positive means cooling upward.
        double atmospheric_horizon_lift();
        double mean_instellation();                         // relative to Earth=1

        Planet();
        ~Planet() { if (orbit) delete orbit; if (atm) delete atm; }

        json to_json();
        bool from_json(const json& j);

        bool guess_has_rings();
        void generate_ring_parameters(bool guarantee_rings = false);        // e.g. if we have a map file

    protected:
        bool cache_in_cons_hz = false;
        double cached_in_cons_hz = -1;
        Star* cached_hz_host = nullptr;
        double cached_hz_mass = -1, cached_hz_temperature = -1, cached_hz_magnitude = -1, cached_hz_stellar_sma = -1;
        double cached_hz_eccentricity = -1, cached_hz_luminosity = -1;
        Star* statistics_host = nullptr;
        int statistics_host_index = -1;
        bool statistics_hz = false;

        // Reuse the altitude-independent terms across sky objects in the same frame.
        // The epoch, surface pressure, and stored temperature identify the inputs.
        struct RefractionConstants
        {
            double pressure_ratio, tempfactor, min_calc_alt, k;
            double extra_at_horizon_deg, k_extra, shape90, ceiling_deg;
            double temperature_k;
            double key_jd = -1e300, key_pressure = -1e300;
            bool valid = false;
        } refr_cache;

        const RefractionConstants& refraction_constants();
    };

    bool render_saved_planet(CelestialObject* object,
        const std::function<void(CelestialObject*)>& render);

    struct AstorbRow
    {
        uint32_t number;
        std::string name;
        float diam = 0, sma = 0, incl = 0;
        Planet *cel = nullptr;
    };
}

Point refract_true_point(Point pt);
Point refract_true_point(Point pt, double alt_rad);

extern std::vector<alienorum::AstorbRow> astorb;

#endif
