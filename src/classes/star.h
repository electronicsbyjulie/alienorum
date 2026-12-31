
#ifndef _Star
#define _Star

#include <cstdint>
#include <array>
#include <map>
#include <math.h>
#include "celestial.h"

namespace alienorum
{
    class StarMulti;

    enum class MetallicityRatio : uint8_t { unknown, FeH, MH, CFe, other };

    class Star : public CelestialObject
    {
        public:
        double proper_motion_RA = 0;                // d(RA)/dt, radians / second
        double proper_motion_decl = 0;              // radians / second
        double radial_velocity = 0;                 // meters / second
        bool has_fictional_motion = false;
        Point fictional_epoch_position, fictional_space_velocity;
        void set_fictional_motion(Point space_velocity);
        double apparent_magnitude = 1e29;           // visual/550nm
        double parallax = 0;                        // radians
        double metallicity = NAN;                  // dex relative to solar, on metallicity_ratio's scale
        double metallicity_error_upper = NAN, metallicity_error_lower = NAN;
        MetallicityRatio metallicity_ratio = MetallicityRatio::unknown;
        std::string metallicity_source;
        void set_metallicity_ratio(const std::string& label);
        const char* metallicity_label() const;
        bool has_hydrogen_scale() const
        {
            return metallicity_ratio == MetallicityRatio::FeH || metallicity_ratio == MetallicityRatio::MH;
        }
        private:
        std::string other_metallicity_label;
        public:
        json stellar_abundances = nullptr;
        json stellar_rotation = nullptr;             // Period provenance and supplied/assumed pole fields.
        bool manual_oblateness = false;
        double effective_oblateness() const override;
        json stellar_age = nullptr;                  // Published age, uncertainties and source alternatives.
        json stellar_parameters = nullptr;           // Sources and assumptions for atmospheric and bulk properties.
        mutable std::array<double, 10> evolution_inputs{{NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN}};
        mutable json evolution_result = nullptr;
        json evolution_diagnostics() const;
        void repair_estimated_mass();
        json age_diagnostics() const;
        double estimate_age_gyr() const;
        json luminosity_class_age_diagnostics() const;
        json fictional_origin = nullptr;           // Stable fictional identity and generation provenance.
        json catalog_frame = nullptr;                // Region identity and coordinate origin for split saves.
        json stellar_system = nullptr;               // Physical system, published label, and orbit provenance.
        json chemistry_diagnostics() const;
        bool calibrated_iron_abundance(double& value, double& uncertainty) const;

        double minmag = 0;                          // apparent V mag
        double maxmag = 0;                          // apparent V mag
        double variability_period = 0;              // seconds
        double epoch_max_brightness = J2000;        // JD
        double is_eclipsing_binary = false;
        std::string variability_type;
        json mira_pulsation = nullptr;
        bool is_mira_variable() const;
        void apply_mira_pulsation(double phase);
        double bolometric_luminosity(double tempK = 0) const;
        double mira_surface_brightness() const;

        char spectral_type[32];
        char Bayer[32];
        char Flamsteed[32];
        char Gliese[16];
        int BayerGrkno = -1;
        int FlamsteedNo = -1;
        int GouldNo = -1;
        std::string catalog_number = "";
        char constellation[4] = {0,0,0,0};
        char Gouldcons[4] = {0,0,0,0};
        std::string CCDM, WD;
        std::vector<std::string> catalog_aliases;
        void add_catalog_alias(const std::string &alias);
        std::string gaia_wd_name;
        uint64_t gaia_source_id = 0;
        double gaia_g_magnitude = 1e29;
        bool apparent_magnitude_estimated = false;
        bool wd_color_valid = false;
        unsigned char wd_color_red = 0, wd_color_green = 0, wd_color_blue = 0;
        std::string wd_color_source;
        uint64_t wd_color_revision = 0;
        std::string wd_temperature_source = "unspecified";
        char ccdm_compseq = 0;
        StarMulti* multisys = nullptr;
        char get_component();
        void set_component(char comp, Star* compA);
        std::string local_name;

        uint32_t HR = 0;                            // Harvard Revised catalog number
        uint32_t HD = 0;                            // Henry Draper catalog number
        uint32_t HIP = 0;                           // Hipparcos catalog number
        uint32_t SAO = 0;                           // USNO/SAO catalog number
        uint32_t SB9 = 0;                           // 9th Catalogue of Spectroscopic Binary Orbits designation
        char Bonn_survey[3] = {0,0,0};              // BD = Bonn, CD = Cordoba, CP = Cape Town
        char Bonn_survey_sign = '+';
        int Bonn_survey_declination = 0;            // Declination category
        uint32_t Bonn_survey_sequential = 0;        // Serial number by right ascension.

        bool is_orbit_multiple = false;
        bool has_custom_name = false;
        int has_planets = 0;
        int has_hz_planets = 0;
        int has_uncertain_planets = 0;
        int has_uncertain_hz_planets = 0;
        double planet_statistics_temperature = NAN, planet_statistics_magnitude = NAN, planet_statistics_luminosity = NAN;
        std::vector<int> pl_indices;
        void refresh_planet_statistics();
        bool tmp_vis_flag = false;                  // Used only for rendering.
        bool has_disk = false;                      // E.g. dust, debris, cometary, asteroid belt, etc.
        bool rot_axis_known = false;
        bool has_hot_jupiter = false;
        double disk_heliocen_inclination = 0, disk_heliocen_node = 0;
        double disk_inner_edge_sma = 0;             // meters; e.g. a debris/Kuiper-analog belt's inner edge, when known
        double planets_heliocen_inclination = 0, planets_heliocen_node = 0;
        double rot_heliocen_incl = 0, rot_heliocen_node = 0;
        double m_bol = 0;
        bool is_faved = false;

        Star();
        ~Star();

        void update_location(double tmnow);         // Apply proper motion and re-derive 3D coordinates from the result.
        void rename_from_Bayer_Flamsteed();
        bool matches_constellation(const char* search_cons);
        bool is_sunlike();
        bool is_in_visible_box(Point seen_from);
        bool is_really_truly_in_visible_box(Point seen_from);
        void make_universally_visible();
        inline bool is_universally_visible() { return _is_always_visible || is_faved; }

        double estimate_temperature() const;        // Based on BV color
        double thermal_reference_temperature() const;
        static double gravity_darkened_temperature(double reference_kelvin, double flattening, double cos_latitude_squared);
        double estimate_luminosity(double tempK);   // Returns luminosity in solar units.
        double estimate_mass();
        void estimate_BV();                         // Blackbody value from estimated temperature from MK spectral type
        void estimate_UB();                         // "
        void estimate_BV(double tempK);             // Blackbody value from known temperature
        void estimate_UB(double tempK);             // Blackbody value from known temperature

        static void load_main_seq_dat();

        static double get_mseqidx_from_sptyp(const char* sptyp);
        static double get_mseqidx_from_mass(double mass);
        static double get_mseqidx_from_rad(double rad);
        static double get_mseqidx_from_lum(double lum);
        static double get_mseqidx_from_temp(double tempK);
        static double get_mseqidx_from_BV(double BV);

        static double interpolate_mseq_mass(double mseqidx);
        static double interpolate_mseq_rad(double mseqidx);
        static double interpolate_mseq_lum(double mseqidx);
        static double interpolate_mseq_temp(double mseqidx);
        static double interpolate_mseq_BV(double mseqidx);

        bool is_hot_ob_star() const;
        bool is_main_sequence() const;
        double expected_main_sequence_absmag() const;
        bool is_mseq_absmag_outlier(double threshold = 1.5, double* diff = nullptr) const;
        bool correct_main_sequence_absmag(double threshold = 1.5);
        static int audit_and_correct_main_sequence_stars(CelestialObject** cels, double threshold = 1.5);

        double estimate_radius(bool skip_mainseq = true);
        bool apply_published_wd_color();
        std::vector<std::string> supplemental_catalog_numbers() const;
        bool resolve_wd_color(Color &linear_rgb, std::string *source = nullptr);

        static double temperature_from_BV(double BV);
        static double degenerate_radius(double mass_grams);         // meters. Grams in, like every other mass here.
        static double bolometric_correction(double t_eff);

        // Coefficients of the quadratic limb-darkening law,
        //     I(mu)/I(0) = 1 - a*(1 - mu) - b*(1 - mu)^2,
        // interpolated on the effective temperature and log g of this star.
        void limb_darkening_coefficients(double &a, double &b);

        bool is_white_dwarf() const;
        bool is_hot_subdwarf() const;
        bool is_evolved() const;
        void gotta_be_named_something();
        void assign_identifier_name();       // Custom name > Bayer > Flamsteed > GJ > Gould > HD > HIP > other identifiers.
        json to_json();
        bool from_json(const json& j);
        void make_companion_of(Star* primary, char comp = 'B');

        int get_planet_count();
        int get_hz_planet_count();

    protected:
        Box visible_area;
        bool visible_area_set = false;
        bool _is_in_visible_range = true;
        bool _is_always_visible = false;            // for Sun and constellation line termini
    };

    enum stellar_regime_t
    {
        regime_none = 0,            // nothing to do
        regime_degenerate,          // white dwarf
        regime_substellar,          // brown dwarf
        regime_stellar              // main sequence, subgiant, giant, supergiant
    };

    stellar_regime_t stellar_regime(CelestialObject *cel);
    std::string wd_identifier_key(const std::string &identifier);
    std::string stellar_alias_key(const std::string &identifier);
    std::vector<Star*> stellar_alias_matches(const std::string &identifier);
    std::string wd_color_gaia_identifier(const std::string &identifier, bool catalog_alias_only = false);
    uint64_t wd_color_data_revision();
    int associate_wd_color_identifiers(CelestialObject **objects);

    class StarMulti
    {
        public:
        ~StarMulti();
        void add_member(Star* s, char comp);
        void remove_member(Star* s);
        Star* get_member(char comp);
        char is_member(Star* s);
        int num_members();
        char next_available();
        void unlink();                              // Call this before deleting object and before deleting any stars.
        char get_allocated();
        void merge(StarMulti *other);

        protected:
        Star** members = nullptr;
        char allocated = 0;
    };
}

void rename_all_from_Bayer_Flamsteed();
void Gliese_doubles_fix();

#define mseqmin  3
#define mseqmax 70
extern double msq_mass[mseqmax], msq_rad[mseqmax], msq_lum[mseqmax], msq_temp[mseqmax], msq_BV[mseqmax];
extern alienorum::Star **hdcache, **hipcache;

// Cross-catalog Durchmusterung (BD/CD/CP) lookup, keyed by bonn_survey_key().
extern std::map<std::string, alienorum::Star*> dmcache;
extern std::vector<Star*> favestars;
extern bool show_favestars, label_favestars;
std::string bonn_survey_key(const char* survey, int declination, unsigned int sequential, char sign = '+');

#endif
