#ifndef _CelestialObject
#define _CelestialObject

#include <string>
#include <stdio.h>
#include <setjmp.h>
#include <map>
#include <vector>
#include <unordered_map>
#include <cstdint>
#include <array>
#include <memory>
#include "jpeglib.h"
#include "png.h"
#include "point.h"
#include "alert_flags.h"
#include "color.h"
#include "elevationgrid.h"

namespace alienorum
{
    class Planet;
    class SurfacePhase;
    struct SurfacePhaseRect;
    struct LocalClimate;
    struct LocalSurfaceState;
    struct BodyRotationModel;
    enum cel_obj_type
    {
        // The types are numbered by hierarchy in case of name conflicts, so that e.g. stars cannot orbit moons etc.
        // WARNING: Changing these constants BREAKS COMPATIBILITY.
        galaxy = 0x100,
        star = 0x200,
        least_planet = 0x300,
        gas_giant = 0x300,
        ice_giant = 0x301,
        hot_jupiter = 0x310,
        clearskies = 0x401,
        waterworld = 0x410,     
        hycean = 0x418,
        icy = 0x502,
        rocky = 0x503,          // includes Venusian
        lavaworld = 0x504,
        most_planet = 0x507,
        icy_tailed = 0x511,
        artificial = 0xf00
    };

    inline bool compare_types(cel_obj_type type_center, cel_obj_type type_orbiter)
    {
        if (type_center >= least_planet && type_center <= most_planet) type_center = least_planet;
        if (type_orbiter >= least_planet && type_orbiter <= most_planet) type_orbiter = most_planet;

        return type_center <= type_orbiter;
    }

    // Which body types have a solid surface with procedural rocky or lava maps and carry bump
    // data worth reusing. Kept in one place because load_textures() and mark_for_map_regen()
    // both branch on it, and the two lists had drifted apart.
    inline bool uses_rocky_map(cel_obj_type type)
    {
        return type == rocky || type == icy || type == waterworld || type == hycean || type == lavaworld;
    }
    inline bool uses_gaseous_map(cel_obj_type type)
    {
        return type == gas_giant || type == ice_giant || type == hot_jupiter || type == clearskies;
    }

    enum cel_obj_class
    {
        class_galaxy = 1,
        class_star,
        class_planet,
        class_moon,
        class_comet,
        class_satellite,
        class_unknown = 10000
    };


    struct my_jpeg_error_mgr
    {
        struct jpeg_error_mgr pub;	/* "public" fields */
        jmp_buf setjmp_buffer;	/* for return to caller */
    };

    class CelestialObject;

    struct OsculatingElement
    {
        double epoch = 0;
        double eccentricity = 0;
        double inclination = 0;
        double ascending_node = 0;
        double arg_perifocus = 0;
        double T_periapsis = 0;
        double mean_anomaly = 0;
        double semimajor_axis = 0;
        double period = 0;

        static OsculatingElement* read_from_file(std::string filename, uint64_t *elements_read);
    };

    class Orbit
    {
        public:
        enum class Source { unknown, catalog, calculated, assumed, fictional };

        CelestialObject* center = nullptr;
        std::string center_name;                    // Only used for loading from universe file.
        double ascending_node = 0;                  // RADIANS!
        double inclination = 0;                     // RADIANS!
        double semimajor_axis = 0;
        double photocentric_semimajor_axis = 0;     // metres, published scale of the combined light.
        double eccentricity = 0;
        double arg_periapsis = 0;                   // RADIANS!

        double prec_node = 0;                       // radians/second
        double proc_argperi = 0;                    // radians/second

        double mean_anomaly = 0;                    // RADIANS!
        double epoch = J2000;                       // JD
        bool epoch_is_transit = false;
        double period = 0;                          // seconds. Zero on an open orbit, which has none.
        Source period_source = Source::unknown;
        Source axis_source = Source::unknown;
        Source eccentricity_source = Source::unknown;

        // An escaping body -- a comet on a parabola or a hyperbola -- has no semimajor axis worth
        // the name and no mean anomaly to run round it, so it is anchored on the one point it does
        // have: its perihelion, and the moment it passes through it. semimajor_axis then holds the
        // *magnitude* |q/(1-e)| purely as a scale length for the code that culls distant objects by
        // orbit size, and is a placeholder on a parabola, where the true value is infinite.
        double periapsis_distance = 0;              // meters. Zero means "closed orbit, read semimajor_axis".
        double T_periapsis = 0;                     // JD of perihelion passage.

        bool is_open() const { return eccentricity >= 1; }

        double heliocentric_inclination = 0;
        double heliocentric_node = 0;
        bool heliocentric_inclination_assumed = false;
        bool heliocentric_node_assumed = false;
        double host_spin_orbit_angle = NAN;        // Radians between the host spin and this orbit.

        Rotation laplace;
        OsculatingElement *osculating = nullptr;
        uint64_t num_osc = 0;

        ~Orbit();
        CelestialLocation compute_3d_location(double epoch);
        bool read_osc_elements(std::string cel_name);
        void interpolate_osculating_e(double for_epoch,
            double& n, double& i, double& w, double& a, double& e, double& m, double& p,
            double& precn, double& procarg,         // Bescause we interpolate, we only will die without these if using mean elements.
            double& eff_epoch);
        void compute_period(double my_mass = 0);
        void compute_semimajor_axis(double my_mass = 0);
        void compute_center_mass(double my_mass = 0);
        json to_json();
        bool from_json(json j);
    };

    // One impact crater: a bowl with a rim (and a central peak above a size threshold) stamped
    // into the bump map, plus optional rays and rim brightening in the color data. Center is a
    // unit vector on the sphere; sizes are angular, so resolution- and radius-independent.
    struct Crater
    {
        double cx, cy, cz;                  // unit vector, crater center
        double angular_radius;              // radians
        double reach_factor;                // how far past angular_radius (in units of it) the rim/ejecta fade out
        double depth, rim_height, rim_width, central_peak;
        bool has_rays;
        double ray_freq, ray_phase, ray_sharpness, ray_extent_factor;
        // Tangent-plane basis at the crater center, for measuring ray bearing.
        double ex, ey, ez, tnx, tny, tnz;
    };

    class AtmosphereComposition
    {
        public:
        double H2_portion = 0;
        double He_portion = 0;
        double N2_portion = 0;
        double O2_portion = 0;
        double O3_portion = 0;
        double CO2_portion = 0;
        double CH4_portion = 0;
        double SO2_portion = 0;
        double H2O_portion = 0;
        double H2S_portion = 0;
        double HCN_portion = 0;
        double NH3_portion = 0;
        double C2H6_portion = 0;
        double N2O_portion = 0;
        double CO_portion = 0;
        double Ar_portion = 0;

        CelestialObject *cel = nullptr;
        AtmosphereComposition(CelestialObject *obj) { cel = obj; }

        void enforce_integrity();
        double mean_molar_mass();                   // kg/mol, renormalized; Earth air if empty
        void generate_fictitious_gas_giant();
        void generate_fictitious_ice_giant();
        void generate_fictitious_venusian();        // doubles as martian
        void generate_fictitious_titanean();
        void generate_fictitious_habitable();
        void generate_fictitious_for_planet(cel_obj_type t);        // does not call habitable! have to call habitable separately.

        json to_json();
        bool from_json(json j);
    };

    class Atmosphere
    {
        public:
        double surface_pressure = oneatm;
        bool pressure_supplied = false;
        struct SeasonalPressure
        {
            double period_days = 0;
            std::vector<std::pair<double, double>> samples;
            double fraction_at(double julian_date) const;
            bool from_json(const json& record);
        } seasonal_pressure;
        // Scenario inputs and diagnostic output for an inferred pressure; never an observation.
        json pressure_model = nullptr;
        double tau = 0;
        double particulates = 0;
        CelestialObject *cel = nullptr;
        AtmosphereComposition* comp = nullptr;

        Atmosphere(CelestialObject *obj) { cel = obj; }
        ~Atmosphere() { if (comp) delete comp; }

        AtmosphereComposition* ensure_composition() { if (!comp) comp = new AtmosphereComposition(cel); return comp; }
        void calculate_tau(double pressure);

        json to_json();
        bool from_json(json j);
    };

    enum class SurfaceMaterial : unsigned char
    {
        unknown,
        ground,
        water,
        vegetation,
        ice,
        frost
    };

    namespace volcanism { struct Vent; }

    class Map
    {
        protected:
        JSAMPARRAY jpeg_image_buffer = nullptr;                     // Points to large array of R,G,B-order data
        // EasyBMP::Image *bmp;

        unsigned char *red_data = nullptr, *green_data = nullptr, *blue_data = nullptr;
        double *bump_data = nullptr;
        std::vector<double> flat_bump_source;
        ElevationGrid calibrated_bump;
        std::unique_ptr<Map> lava_emission;
        std::vector<bool> active_caldera_floor;
        std::vector<SurfaceMaterial> surface_materials;
        std::shared_ptr<SurfacePhase> water_phase;
        std::shared_ptr<LocalClimate> initial_surface_climate;
        unsigned int initial_climate_generation = 0;
        std::unordered_map<std::uint64_t, std::uint32_t> uniform_regions;
        unsigned int uniform_region_generation = 0;
        unsigned int cloud_opacity_generation = 0;
        unsigned int cloud_gap_generation = 0;
        bool cached_cloud_gaps = false;
        double cached_cloud_opacity = 0;
        unsigned long image_height = 0;                             // Number of rows in image
        unsigned long image_width = 0;                              // Number of columns in image
        unsigned long allocated = 0;
        
        double lat_scale = 0, lon_scale = 0, inv_lat_scale = 0, inv_lon_scale = 0;
        CelestialObject *mcel = nullptr;

        static constexpr unsigned int idx_not_ready = 0xFFFFFFFFu;

        unsigned int idx_of(double latitude, double longitude);
        std::uint32_t uniform_region(unsigned long left, unsigned long top, int level);
        bool region_matches(unsigned long left, unsigned long top, unsigned long right, unsigned long bottom,
            unsigned long tile_left, unsigned long tile_top, int level, std::uint32_t target);
        void paint_volcanic_surface(const std::vector<volcanism::Vent>& vents, double radius_m, double flux);
        void stamp_craters(CelestialObject *cel, double bump_scale);
        void generate_surface_rings(CelestialObject *cel);

        static unsigned int next_gen();
        const unsigned int instance_generation = next_gen();

        public:
        unsigned int gen = 0;
        bool procedurally_generated = false;
        Map* emission_map() const { return is_complete() ? lava_emission.get() : nullptr; }
        bool active_caldera_at(double latitude, double longitude);
        Map() { ; }
        Map(CelestialObject* joined_cel) { mcel = joined_cel; }
        void set_owner(CelestialObject* owner) { mcel = owner; }

        void touch_gen() { gen = next_gen(); }
        unsigned int instance_id() const { return instance_generation; }
        unsigned int surface_revision() const;
        uint64_t water_phase_revision() const;
        std::shared_ptr<SurfacePhase> phase_state() const { return water_phase; }
        uint64_t water_phase_near(double latitude, double longitude, double radius_m, double distance_m) const;
        bool next_water_phase_patch(uint64_t after, SurfacePhaseRect& rect) const;
        void update_water_phase(const LocalClimate& climate, double epoch, double latitude, double longitude,
            double salinity, double pressure, double water_level, double bump_scale, bool ocean_world);
        void update_water_phase_tile(const LocalClimate& climate, double epoch, double latitude, double longitude,
            double salinity, double pressure, double water_level, double bump_scale, bool ocean_world);
        std::vector<SurfacePhaseRect> water_phase_patches(uint64_t after, size_t pixels = 655360) const;
        RGB3 original_phase_color(unsigned long column, unsigned long row) const;
        void update_night_phase(Map* source);
        bool sync_phase_composite(Map* source, Map* clouds, bool night);
        SurfaceMaterial phase_material(unsigned long column, unsigned long row, SurfaceMaterial base) const;
        bool phase_ocean_at(double latitude, double longitude);
        LocalSurfaceState surface_state_at(double latitude, double longitude, const LocalClimate& climate,
            double salinity, double pressure, bool use_current_climate = false);
        json water_phase_to_json() const;
        void water_phase_from_json(const json& saved);

        bool load_from_bmp(std::string filename, bool as_bump = false, double bump_scale = 20000);
        bool load_from_jpeg(std::string filename, bool as_bump = false, double bump_scale = 20000, double bump_offset = 0);
        bool load_from_png(std::string filename, bool as_bump = false, double bump_scale = NAN, double bump_offset = 0);
        bool load_calibrated_bump(std::string filename, double bump_scale, double bump_offset);
        bool save_to_png(std::string filename, bool as_bump = false);
        void correct_colors(double rtot, double gtot, double btot);
        inline bool has_bump_data() const
        {
            return bump_data && image_height;
        }
        bool has_calibrated_bump() const { return !calibrated_bump.empty(); }
        const ElevationGrid& calibrated_elevations() const { return calibrated_bump; }
        inline bool has_rgb_data() const
        {
            return red_data && green_data && blue_data && image_height;
        }
        inline bool is_complete() const
        {
            return has_rgb_data() && gen > 0;
        }
        void resample_bump_data(unsigned int new_resolution);
        void rescale_bump(double old_scale, double old_offset, double scale, double offset);
        void _map_resample_bump_regen_rocky(CelestialObject *cel);

        RGB3 color_at(double latitude, double longitude);
        double mean_cloud_opacity();
        bool cloud_texture_has_gaps();
        Color mean_texture_color(CelestialObject* body) const;
        double texture_bv(CelestialObject* body) const;
        bool texture_color_exempt(const Planet* body) const;
        void calibrate_texture_bv(CelestialObject* body, double target);
        std::pair<RGB3, SurfaceMaterial> surface_at(double latitude, double longitude);
        std::pair<RGB3, SurfaceMaterial> surface_pixel(unsigned long column, unsigned long row) const;
        std::array<double, 4> surface_pixel_bounds(unsigned long column, unsigned long row) const;
        SurfaceMaterial material_at(double latitude, double longitude);
        std::pair<RGB3, SurfaceMaterial> underlying_surface_at(double latitude, double longitude);
        bool color_within_cap(double latitude, double longitude, double angle, RGB3 &color,
            bool allow_equal_pixels = false);
        RGB3 color_at_bilinear(double latitude, double longitude) const;
        double elevation_at(double latitude, double longitude);     // Returns meters.
        double elevation_at_bilinear(double latitude, double longitude) const;
        void generate_rocky_map(CelestialObject *cel);
        void generate_lava_map(CelestialObject *cel, bool is_night = false);
        void generate_gas_giant_map(CelestialObject *cel);
        void generate_overcast_sky(CelestialObject *cel);
        bool generate_water_cloud_map(CelestialObject *cel);
        void generate_stellar_map(CelestialObject *cel);
        void generate_ring_map(CelestialObject *cel, int resolution, double rel_inner_radius, double mean_opacity, Map* transparency_map);
        void mark_for_map_regen(CelestialObject *cel, bool discard_bump = false);
        void overlay_cloud_map(Map *clouds);
        void obscure_with_clouds(Map *clouds);
        bool create_merged_day(Map *surf, Map *clouds);
        bool create_merged_night(Map *night, Map *clouds);
        virtual ~Map();

        // For the GPU texture cache (gputex.h): size of the equirectangular grid, and a bulk
        // RGBA8 export into a caller-allocated width*height*4 buffer, so the channel arrays
        // themselves stay private.
        inline unsigned long get_width() const { return image_width; }
        inline unsigned long get_height() const { return image_height; }
        void export_rgba(unsigned char *out) const;

        // As export_rgba(), for bump_data: width*height caller-allocated floats, in metres like
        // elevation_at(), all 0 when there is no bump data.
        void export_bump(float *out) const;
        std::array<unsigned long, 2> bump_raster_size() const;
        void export_bump_raster(float* out) const;
        std::array<double, 2> bump_elevation_range() const;
    };

    class Locale
    {
        public:
        std::string name;
        double lat, lon, tz;                    // degrees, degrees, seconds
        bool user_added = false;
        bool user_modified = false;
        DST_Rule dst_rule = dst_none;

        Locale() {}
        Locale(json from_json);

        ~Locale() = default;
        Locale(const Locale& other) = default;
        Locale& operator=(const Locale& other) = default;
        Locale(Locale&& other) noexcept = default;
        Locale& operator=(Locale&& other) noexcept = default;
    };

    class CelestialObject
    {
        protected:
        cel_obj_class _class = class_unknown;

        public:
        int seqno = -1;
        bool deleted = false;

        double mass = 0;                            // grams
        double volumetric_mean_radius = 0;          // meters
        double oblateness = 0;
        double temperature = 0;                     // Kelvins
        double sidereal_rotational_period = 0;      // seconds
        double right_ascension = 0;                 // RADIANS!
        double declination = 0;                     // RADIANS!
        double obliquity = 0;                       // Equatorial inclination to orbit or to plane of Earth's sky. RADIANS!
        double equinox = 0;                         // RADIANS!
        double equinox_eff = 0;
        // Where zero hours of right ascension falls, in this body's own equatorial frame. Not the
        // same number as equinox_eff, which measures the axis's lean around the *orbit*; the two
        // frames have different zero directions and coincide only on Earth. Derived in
        // update_orbit_location(). RADIANS!
        double equinox_RA = 0;
        double precession = 0;                      // radians/second
        double distance = 0;                        // meters
        bool distance_known = false;
        bool known_poles = false;
        bool home_world = false;
        bool has_eumetsat_clouds() const
        {
            return home_world && cloud_map && cloud_map->is_complete() && !cloud_map->procedurally_generated;
        }
        bool map_inverted = false;
        std::vector<std::string> orbit_center_codes;
        bool estimated_poles = false;
        double lon_J2000_offset = 0;
        int rnd_seed = 0;
        std::mt19937 rng;
        int cel_rand();
        double cel_frand(double min, double max);
        double stellar_day();                       // solar day if from any of the Sun's planets
        bool overcast = false;                      // e.g. Venus and Titan that never see clear sky.

        double epoch = J2000;                       // JD
        double absolute_magnitude = 0;
        double UB_color = 0;
        double BV_color = 0;
        double VR_color = 0;
        double RI_color = 0;
        // Observed photometry and empirical colors for real objects outrank texture estimates.
        bool is_bv_observed = false;
        bool lock_bv_color = false;

        bool user_added = false;
        bool user_edited = false;

        cel_obj_type type = star;
        char name[name_max_len];
        int namelen = 0;                            // cached for find_object performance.
        std::string origname = "", origcenname = "";
        std::string source_universe;

        Map *surf_map = nullptr, *cloud_map = nullptr, *night_map = nullptr,
            *ring_map = nullptr, *ringx_map = nullptr;
        Map *merged_day_map = nullptr, *merged_night_map = nullptr;
        double m_bump_scale = 0;
        unsigned int merged_day_cloud_gen = 0, merged_day_surf_gen = 0;
        unsigned int merged_night_cloud_gen = 0, merged_night_map_gen = 0;
        bool transparent_clouds = false;
        bool has_real_maps = false;
        Locale *locales = nullptr;
        int nlocales = 0;
        bool locales_loaded = false;
        float drawnx=-1e9, drawny=-1e9, drawnxmin=-1e9, drawnxmax=-1e9, drawnymin=-1e9, drawnymax=-1e9;
        bool looked_for_maps = false, ignore_map_files = false;
        bool missing_rotation_reported = false;           // Transient diagnostic latch; never serialized.
        unsigned int fictitious_map_height = 768;            // Good enough for flying around and sun clocks but inadequate for world building.
        bool onscreen = false;
        bool label_shown = false;
        HorizonAlertFlag alert_rise = false;
        HorizonAlertFlag alert_set = false;
        double prev_horizon_alt = -999.0;
        bool has_prev_horizon_alt = false;

        CelestialObject();
        virtual ~CelestialObject();
        Map* get_day_map();
        void update_texture_color();
        Map* surface_night_map() const;
        bool clouds_are_transparent() const;
        Map* get_night_map();
        CelestialLocation location;
        bool lock_equatorial_plane = false, lock_system_plane = false;
        Orbit* orbit = nullptr;                     // Most stars won't have an orbit, unless we get into stellar orbital mechanics.
        CelestialObject *cenobj = nullptr;
        Point tmprel, viewrel;
        double get_horizon_angle();
        double get_horizon_distance();
        double timeofday();
        bool set_rotation_model(const json& record);
        bool has_rotation_model() const { return static_cast<bool>(rotation_model); }
        void use_manual_rotation();
        Point prime_meridian_direction();
        void set_texture_light_time(double seconds);
        double local_solar_time(double lon);
        int read_locales(std::string json_fname);
        const Locale* nearest_locale(double latitude, double longitude, double max_distance) const;
        inline bool is_tidal_locked() { return orbit ? (fabs((sidereal_rotational_period / orbit->period) - 1) < 0.01) : false; }

        CelestialObject* get_light_center();
        double estimate_surface_gravity();
        virtual double effective_oblateness() const { return oblateness; }
        double get_equatorial_radius();
        double viewer_magnitude(CelestialLocation seen_from);
        static double distance_from_magnitudes(double apparent, double absolute);
        std::string RA_as_hms(double seen_equinox);
        std::string Decl_as_degms();
        std::string RA_as_hms(CelestialLocation seen_from, double seen_equinox);
        std::string Decl_as_degms(CelestialLocation seen_from);
        void RA_from_hms(std::string);
        void Decl_from_degms(std::string);
        double RA_as_radians(CelestialLocation seen_from, double seen_equinox);
        double Decl_as_radians(CelestialLocation seen_from);
        double Decl_as_radians_refracted(CelestialLocation seen_from);

        std::string scaled_distance(CelestialLocation fromwhere, bool is_low_orbit_sat = false);
        void randomize();
        uint32_t texture_seed() const;
        double density() const;
        double Hill_sphere_radius();
        double Roche_limit(const CelestialObject* orbiter = nullptr) const;
        json to_json();
        bool from_json(const json& j);
        // Update retains elevations; an explicit Regenerate discards them.
        void mark_all_maps_for_regen(bool discard_surface_bump = false);
        void generate_water_clouds();

        bool operator<(const CelestialObject& other) const;

        protected:
        int read_locales_json(json from_json);
        void update_orbit_location(double tmnow, Rotation* custom_reference_plane = nullptr);
        void update_rotation_model();
        std::shared_ptr<BodyRotationModel> rotation_model;
        bool manual_rotation = false;
        double _currM = 0;
        double _currTOD = 0;

        public:
        inline cel_obj_class typeclass() const { return  _class; };
        const double& curr_mean_anom = _currM;
    };
    double sample_orbit_inclination(const CelestialObject& object, double angle, double sense);
}

extern CelestialObject **cels, *mycenobj;
extern std::vector<std::vector<CelestialObject*>> first_letter_index;
extern std::map<std::string,std::vector<CelestialObject*>> constellation_index;
bool append_cel(CelestialObject* cel);          // maintain indices; false if the array is full
void invalidate_frame_objects();

Point to_viewer_plane(Point pt, int sign = 1);

extern bool *celskip, *discinstead;
extern double *vmag_cache, *bloomrad_cache, *angular_radius;
extern CelestialObject *biggest_cel;
extern CelestialLocation here;
extern double azimuth_correction, bigcel_sz;
extern Locale *is_a_locale_under_cursor, *selected_locale;

extern std::vector<CelestialObject*> lsyscache;

#endif
