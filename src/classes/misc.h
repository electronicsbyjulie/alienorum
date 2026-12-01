
#ifndef _AlienorumMisc
#define _AlienorumMisc

#include <string>
#include <cstdio>
#include <stdexcept>
#include <vector>
#include <queue>
#include <ctime>
#include <thread>
#include <mutex>
#include <atomic>
#include <cURLpp_single/cURLpp.hpp>
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
// #include "EasyBMP/EasyBMP.hpp"
#include "noise.h"

#ifdef _WIN32
#define _FILESLASH "\\"
#else
#define _FILESLASH "/"
#endif
#define _FSSTR std::string(_FILESLASH)

#define name_max_len 40

using namespace alienorum;
using json = nlohmann::json;

#define _pi 3.141592653589793238462643383
#define half_pi (_pi * 0.5)
#define light_year 9460730472580800.0
#define light_year_sq (light_year*light_year)
#define parsec 3.08567758128E+16
#define AU 149597870700.0
#define invAU (1.0 / AU)
#define oneday 86400
// The tropical year, written as whole days plus the odd 5h48m45s -- which is what those three
// trailing terms are. 365.0, not 365: the point of the decimal is to make the whole expression
// double, so that "120 * oneyear" in draw_objects() does not overflow int (it did, and the comet
// orbit trace ran backwards as a result) and so that "oneyear/oneday" is a real division rather
// than an integer one that truncates 365.2422 to 365.
//
// Writing the leading term as 365.2422 instead would do both of those too, but counts the
// fraction twice -- 365.2422 days *plus* another 5h48m45s -- giving a year of 365.4844 days,
// 0.24 days long, which propagates into every proper motion, orbital period, precession rate and
// epoch conversion that reads this.
#define oneyear (365.0 * oneday + 5 * 3600 + 48 * 60 + 45)
#define sidereal_year (365.256363004 * oneday)
#define J2000 2451544.5
#define speed_of_light 299792458.0
#define G 6.6743015e-14
#define kB 1.380649e-23
#define STEFAN_BOLTZMANN 5.670374419e-8
#define STEFAN_BOLTZMANN_NORM 4.11659e-11
#define Planck 6.62607015e-34
#define water_freezing 273.15
#define oneatm 101325
#define inv_oneatm (1.0 / 101325)
#define METRES_PER_FOOT 0.3048
#define METRES_PER_MILE (5280.0 * METRES_PER_FOOT)
#define METRES_PER_SECOND_PER_MPH (METRES_PER_MILE / 3600.0)
#define GRAMS_PER_POUND 453.59237
#define POUNDS_PER_SHORT_TON 2000.0
#define GRAMS_PER_SHORT_TON (GRAMS_PER_POUND * POUNDS_PER_SHORT_TON)
#define SQUARE_METRES_PER_SQUARE_FOOT (METRES_PER_FOOT * METRES_PER_FOOT)
#define CUBIC_CENTIMETRES_PER_CUBIC_FOOT (1000000.0 * SQUARE_METRES_PER_SQUARE_FOOT * METRES_PER_FOOT)
#define LB_PER_FT3_TO_G_PER_CM3 (GRAMS_PER_POUND / CUBIC_CENTIMETRES_PER_CUBIC_FOOT)
#define G_PER_KG_TO_OZ_PER_LB (16.0 / 1000.0)
#define FAHRENHEIT_PER_CELSIUS_DEGREE (9.0 / 5.0)
#define WATER_FREEZING_FAHRENHEIT 32.0

// https://doi.org/10.1051/0004-6361/202348690
#define rocky_mass_cutoff (4.37 * earth_mass)
#define giant_mass_cutoff (127.0 * earth_mass)
#define planet_count_mass_cutoff (0.01 * earth_mass)
#define rocky_density_cutoff 3.0
#define giant_density_cutoff 1.8
#define waterworld_min_density 1.0
#define icy_T_cutoff 200
#define lava_T_cutoff 1300

// Lavaworld horizon visual effects toggles
#define lavaworld_heat_shimmer 1
#define lavaworld_crust_fissures 1
#define lavaworld_rock_rain 1
#define lavaworld_mineral_sky 1
#define lavaworld_rock_clouds 1
#define lavaworld_rock_cloud_complexity 3

// Planetary rain visual effects toggles
#define planetary_rain 1
#define show_local_temp 1

#define lunar_mass 7.349E+25
#define earth_mass 5.97217e+27
#define jupiter_mass 1.898e+30
#define solar_mass 1.988475e+33
#define hot_jupiter_density 2.22e+5
#define earth_radius 6.371e+6
#define jupiter_radius 6.9886e+7
#define solar_radius 6.95700e+8
#define earth_absmag (-3.86)
#define earth_albedo 0.434
#define fiftyseven (180.0/_pi)
#define fiftyseventh (_pi/180)
#define arcminute (fiftyseventh / 60)
#define arcsecond (arcminute / 60)
#define color_ref_temp 9758.5
#define sun_temp 5778
#define solar_lum_W 3.828e26
#define U_band 3.6e-7
#define B_band 4.4e-7
#define V_band 5.5e-7
#define R_band 5.9e-7
#define planet_bv_correction (-0.20)

// https://en.wikipedia.org/wiki/Galactic_plane
#define galactic_north_RA_J2000 ((12.0 + 51.0 / 60 + 26.282 / 3600) * 15 * fiftyseventh)
#define galactic_north_Decl_J2000 ((27.0 + 7.0 / 60 + 42.01 / 3600) * fiftyseventh)

// Sgr A*, i.e. the direction of the galactic centre from here, and the Sun's distance to it.
#define galactic_center_RA_J2000 ((17.0 + 45.0 / 60 + 40.04 / 3600) * 15 * fiftyseventh)
#define galactic_center_Decl_J2000 (-(29.0 + 0.0 / 60 + 28.1 / 3600) * fiftyseventh)

// https://en.wikipedia.org/wiki/Poles_of_astronomical_bodies

// https://en.wikipedia.org/wiki/Orbital_pole
#define ecliptic_north_RA_J2000 (18.00 * 15 * fiftyseventh)
#define ecliptic_north_Decl_J2000 ((66.0 + 33.0 / 60 + 38.55 / 3600) * fiftyseventh)

#define MAX_CELOBJS 1048576
#define MAX_HD 359083
#define MAX_HIP 120416
#define _USE_CCDM 1
#define _ALLOW_CCDM_ADDITIONS 0

// Set to 1 for the original startup gradient and stars, or 0 for the constellation image.
#ifndef ALIENORUM_LEGACY_SPLASH_BACKGROUND
#define ALIENORUM_LEGACY_SPLASH_BACKGROUND 0
#endif

// 1 renders filled planetary/lunar discs as GPU-shaded texture-mapped spheres, 0 uses the CPU
// lat/lon-grid polygon renderer.
#define ALIENORUM_GPU_SPHERES 1
#define default_brightness 1.0
#define default_gamma 1.0
#define target_frame_rate 30
const std::time_t J2000_TIME_T = 946684800;
#define nlbltyp 11
#define lbltype_brightest 0
#define lbltype_intrinsic 1
#define lbltype_nearby 2
#define lbltype_Bayer 3
#define lbltype_Flamsteed 4
#define lbltype_Gould 5
#define lbltype_sunlike 6
#define lbltype_planets 7
#define lbltype_planethz 8
#define lbltype_binary 9
#define lbltype_knpole 10
#define nceltyp 8
#define _filter_Hipparcos_stars_appmag 0
#define _filter_Hipparcos_stars_absmag 0
#define _cursor_fade 2
#define normal_best_mag_limit 6.5

#define starlight 0.03
#define sphere_rad_threshold (0.2 * fiftyseventh)
#define gossamer_rings 0.08
#define sphere_impostor_origin_shift_zoom 10000.0
#define sphere_impostor_origin_shift_dist_ratio 1000.0
#define zero_isnt_really_zero 9e-298

#define default_rise_sound_path (std::string("assets") + _FILESLASH + std::string("sounds") + _FILESLASH + std::string("rise.wav"))
#define default_set_sound_path (std::string("assets") + _FILESLASH + std::string("sounds") + _FILESLASH + std::string("set.wav"))

// For sun clock
#define ico_sz 13
#define circ_sz 7
#define ln_spc 10

#define mouse_drag_threshold 3

#define cache_labels 1
#define global_font_size (8.647 * 1.8)

#define NUM_VIEWMODES 8
enum ViewMode
{
    vm_spaceship = 0,
    vm_horizon = 1,
    vm_sunclock = 2,
    vm_skymap = 3,
    vm_system = 4,
    vm_bumpmap = 5,
    vm_thermal = 6,
    vm_model = 7
};

constexpr bool is_surface_map_view(ViewMode mode)
{
    return mode == vm_sunclock || mode == vm_bumpmap || mode == vm_thermal;
}

#define NUM_VPLANES 4
enum ViewerPlaneMode
{
    vplane_local,
    vplane_ICRF,
    vplane_ecliptic,
    vplane_galactic
};

// DST transition rule a locale observes, encoded as a suffix letter on its
// "timezone" string in locales.json: D = US/Canada, E = EU/UK (also used as a
// best-effort approximation for decree-based zones with no fixed formula,
// e.g. Beirut, Jerusalem, Cairo), A = Australia, Z = New Zealand.
enum DST_Rule
{
    dst_none = 0,
    dst_us_ca,
    dst_eu_uk,
    dst_au,
    dst_nz
};

struct DrawLabel
{
    ImFont *font;
    double fontsz = global_font_size;
    ImVec2 pos;
    ImU32 color;                // DO NOT apply rgba_apply_redlight(); draw_cached_labels() does it for you and it's bad to apply redlight twice.
    std::string text;
};

#define debug_planet_class_color 0


extern double magnbase, invlogmagnbase;
extern std::string Greek_letter[24];
extern uint32_t xonsm[13];
extern const std::string WHITESPACE;

std::string ltrim(const std::string &s);
std::string rtrim(const std::string &s);
std::string trim(const std::string &s);
double frand(double lmin, double lmax);
std::string Greek_from_abbrev(char* abbrev);
std::string Greek_from_abbrev(std::string abbrev);
double blackbody_flux(double temperature, double wavelength);               // Kelvins and meters.
int Damerau_Levenshtein(const std::string &s1, const std::string &s2);
bool is_digit_or_dot(char);
bool contains_digits_or_dots(const char*);
bool has_same_numbers(const char*, const char*);
std::string lop_component(const char* name);
bool file_exists(const char* fname);
std::time_t file_age(const char* fname);                                    // seconds

bool download_file(std::string URL, std::string save_path);
bool check_and_download_clouds(const std::string& URL, const std::string& save_path, bool static_clouds = false);
bool check_and_download_earth_clouds(const std::string& URL, const std::string& save_path);
std::vector<std::string> parse_csv_row(const char* data);
time_t from_iso_string(std::string iso_string, const char* format = nullptr);
double fBm(double x, double y, double z, int octaves, double lacunarity, double gain);
double ridged_fBm(double x, double y, double z, int octaves, double lacunarity, double gain);
double probability_density_function(double x, double mean, double stddev);
int sgn(double f);
double sigmoid(double x);
std::string Roman(int num);

bool extract_archive(const char *filename);
bool refresh_gzip_file(const char *filename);

// Takes velocity in m/s and computes the ratio of Δt(moving)/Δt(stationary). The result will always be <= 1.
double compute_time_dilation(double velocity);

std::string squeeze_spaces(const char *s);

// For orbits. Three conics, three equations: an ellipse closes and has a mean anomaly that runs
// round and round, while a comet on a parabola or a hyperbola passes once and never returns, so
// its anomaly is counted from perihelion outwards and has no period to wrap.
double solve_Kepler(double M, double e);                    // M = E - e sin E, returns eccentric anomaly E. e < 1.
double solve_Kepler_hyperbolic(double M, double e);         // M = e sinh H - H, returns hyperbolic anomaly H. e > 1.
double solve_Barker(double Mp);                             // Mp = D + D^3/3, returns D = tan(nu/2). e == 1.

// Sun clock conversions; subtract dispcx or dispcy first. Both return RADIANS!
double lon_from_x(double x);
double lat_from_y(double y);
void enforce_y_pan_limit();

std::string elapsed_time(time_t start, time_t end);

std::string cons_from_alienorumid(const std::string alienorumid);
int grkno_from_abbrev(const char *abbrev);

std::string radians_to_hms(double r);
std::string radians_to_degms(double r);

template<typename ... Args>
std::string string_format( const std::string& format, Args ... args );

template<typename... Args>
std::string string_format(const std::string& format, Args... args)
{
    const int length = std::snprintf(nullptr, 0, format.c_str(), args...);
    if (length < 0) throw std::runtime_error("Error during formatting.");
    std::vector<char> buffer(static_cast<size_t>(length) + 1);
    std::snprintf(buffer.data(), buffer.size(), format.c_str(), args...);
    return std::string(buffer.data(), static_cast<size_t>(length));
}

double atmospheric_tau(double normalized_pressure,
    double co2_fraction,        // Carbon dioxide
    double ch4_fraction,        // Methane
    double h2o_fraction,        // Water vapor
    double n2o_fraction = 0,    // Nitrous Oxide
    double o3_fraction  = 0,    // Ozone
    double so2_fraction = 0,    // Sulfur Dioxide
    double h2s_fraction = 0,    // Hydrogen Sulfide
    double co_fraction  = 0,    // Carbon Monoxide
    double hcn_fraction = 0,    // Hydrogen Cyanide
    double h2_fraction = 0,     // Hydrogen
    double nh3_fraction = 0,    // Ammonia
    double c2h6_fraction = 0    // Ethane
    );

extern const char *lbltypes[nlbltyp], *celtypes[nceltyp];
extern int cbolbls_selected_idx, cboceltyp_selected_idx;
extern double bv_correction;

long long micronow();

// APP STATUS AND SETTINGS
extern std::string loading_msg, default_theme, viewer_theme;
extern std::vector<std::string> themes;
extern std::mutex mtx;
extern const char* vmtext[NUM_VIEWMODES];
extern const char* vptext[NUM_VPLANES];
extern ViewerPlaneMode vplane_mode;
extern ViewMode view_mode;
extern DST_Rule viewer_dst, viewer_home_dst;
extern int ncelobjs, selected, trackidx, cursor_size, circle_size, xaorngsim, objinfwnd_hei, timeout_ms, lmx, lmy, whereami, iamhome, took_off_from,
    tookoff_countdown, nsatobjs, is_an_obj_under_cursor, planets_lblcut, celidx_sel_in_sysxplor, first_sat, inside_galaxy_idx, numfails;
extern double system_view_yaw, system_view_pitch;
extern double azimuth, altitude, spin, global_gamma, zoom, mag_limit_adjusted, vm, vmfr, obj_magn_under_cursor, velocmag, JDnow, lbllsys_mass_lim,
    neighb_rthresh, viewer_lat, viewer_lon, viewer_home_lat, viewer_home_lon, viewer_tz, viewer_home_tz, viewer_gamma, viewer_eye_height, dev_dial, dev_dial_step;
extern bool firstrun, done, show_grid, show_consln, show_xonsm, show_labels, show_orbits, lbl_localsys, show_sats, show_axes, satview_upsidedown, show_dev_dial,
    show_localsys, label_galaxies, show_galaxy_band, is_mouse_over_window, draggable, dragging, dragged, viewchanged, updating_sats, editing,
    generating_fic_texture, focus_findbox, whtbkgd, objinfwnd, statuswnd, objedtwnd, astwnd, cometwnd, satwnd, addcelwnd, hide_mouse, searched, show_terrain, show_clouds,
    draw_actual_conslines, explorer, neighborhood, locwnd, show_taucalc, randomize_txgen, save_viewer_latlon, have_Gliese, have_BSC, have_HIP,
    have_Uranio, have_WD, have_CCDM, have_SB9, have_astorb, have_comets, have_exo, have_RC3, have_UNGC, have_GCVS, fancy_star_col,
    show_sky_worlds, sky_worlds_on_planetfall,
    noexo, nosats, keyprobe, mouse_over_menu, menu_clicked, radio_silence, local_tmstep, shortnames, showfails, show_tentative_exoplanets,
    use_imperial_units;
extern std::atomic<bool> abort_load;
extern std::atomic<bool> load_completed;
extern std::atomic<int> texture_loads_pending;
extern std::vector<DrawLabel> labels2draw;
extern std::string objname, viewer_locale;
extern double simnow, npaz, luminous_flux, sclk_scale, myeq;
extern double appmagn_lblcut, absmagn_lblcut, distance_lblcut, intrinsic_cutoff, sphere_quality;
extern int wkday, menu_ht, cbo_edt_units, npointedstar;
extern const char* compass[16];
extern PerlinNoise pn;
extern bool exocons_is_generating;
extern std::string file_command_error;

#endif
