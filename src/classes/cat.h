
#ifndef _CatalogReader
#define _CatalogReader

#include <string>
#include <vector>
#include <optional>
#include <unordered_map>
#include <map>
#include <set>
#include <fstream>
#include <random>
#include <cmath>
#include "point.h"
#include "galaxy.h"
#include "cons.h"
#include "planet.h"
#include "moon.h"
#include "comet.h"

extern std::vector<std::string> known_catalog_names;
extern Star **hdcache, **hipcache;
extern std::map<std::string, Star*> dmcache;

#define auto_match_multiples 0

namespace alienorum
{
    class ExactStarSearchIndex;
    // Flattened row of the NASA Exoplanet Archive TAP "pscomppars" table, or of a cache line
    // derived from it. Absent fields are NAN / empty, matching how the archive reports them.
    struct ExoRow
    {
        std::string pl_name, hostname, hd_name, hip_name, st_spectype;
        std::string companion_aliases;
        bool catalog_candidate = false;
        double sy_dist=NAN, ra=NAN, dec=NAN, st_lum=NAN, sy_vmag=NAN, st_teff=NAN;
        double st_mass=NAN, st_rad=NAN, st_rotp=NAN;
        double st_age=NAN, st_ageerr1=NAN, st_ageerr2=NAN, st_agelim=NAN;
        double st_met=NAN, st_meterr1=NAN, st_meterr2=NAN;
        std::string st_metratio, st_met_source;
        std::string pl_bmassprov;
        double pl_bmasseerr1=NAN, pl_bmasseerr2=NAN, pl_bmassjerr1=NAN, pl_bmassjerr2=NAN;
        double pl_radeerr1=NAN, pl_radeerr2=NAN, pl_radjerr1=NAN, pl_radjerr2=NAN;
        double pl_bmasselim=NAN, pl_radelim=NAN;
        bool transiting = false;
        bool radius_observed = false;
        double pl_orbinclerr1=NAN, pl_orbinclerr2=NAN;
        double pl_orbincl=NAN, pl_msinij=NAN, pl_msinie=NAN, pl_bmassj=NAN, pl_bmasse=NAN;
        double pl_radj=NAN, pl_rade=NAN, pl_trueobliq=NAN;
        double pl_orbtper=NAN, pl_orblper=NAN, pl_tranmid=NAN, pl_orbper=NAN, pl_orbsmax=NAN, pl_orbeccen=NAN;
    };
}

namespace alienorum
{
    class CatalogReader
    {
        public:
        std::vector<std::string>find_catalogs(std::string path);
        void download_catalogs(bool have_ihc);
        void prepare_stellar_chemistry();
        void apply_stellar_abundances(Star* host);

        static void apply_local_catalog_metadata(CelestialObject** objects);
        static bool is_82_eridani_alias(const std::string& name);
        static bool is_82_eridani_host(const Star& star);
        static int confirmed_82_eridani_orbit(const Orbit& orbit);

        // Source Catalogs for Stars
        int read_Gliese_catalog(CelestialObject** cels, int max);
        int read_BrightStars_catalog(CelestialObject** cels, int max);
        int read_Hipparcos_catalog(CelestialObject** cels, int max);
        bool load_Hipparcos_orbit_line(const char* buffer, CelestialObject** cels, int max, int& offset);
        int read_Tycho_catalog(CelestialObject** cels, int max);
        int read_Uranometria_catalog(CelestialObject** cels, int max);
        int read_WD_catalog(CelestialObject** cels, int max, bool fetch_gaia = false);
        int read_GCVS_catalog(CelestialObject** cels);          // Variability only; adds no stars, so no max.
        int read_stellar_rotation_catalog(CelestialObject** objects);
        struct PastelMeasurement
        {
            int kelvin = 0;
            int error = 0;
            std::string reference;
        };
        struct PastelEstimate
        {
            PastelMeasurement representative;
            int lower = 0;
            int upper = 0;
            size_t publications = 0;
        };
        size_t read_PASTEL_catalog();
        std::optional<PastelEstimate> find_pastel_temperature(const std::vector<std::string>& aliases) const;
        static char spectral_catalog_color(char spectral_class);
        static char stellar_catalog_color(char spectral_class, int lower, int upper, char fallback);

        // Galaxies. UNGC first, its distances being individually measured; RC3 has only radial
        // velocities, useless inside the Local Volume, and skips whatever the UNGC already placed.
        int read_UNGC_catalog(CelestialObject** cels, int max);
        int read_RC3_catalog(CelestialObject** cels, int max);
        int read_cons_boundaries();

        // Binary and Multiple Systems
        int read_CCDM_catalog(CelestialObject** cels, int max);
        int read_SB9_catalog(CelestialObject** cels, int max);

        // Planets, Minor Planets, Comets
        static bool load_asteroid(AstorbRow *r, char *buffer = nullptr);        // If buffer is null, open astorb.dat and search for the astroid matching the row object.
        int read_astorb_catalog(CelestialObject** cels, int max);
        static bool load_comet(CometRow *r, char *buffer = nullptr);            // Same bargain as load_asteroid: pass the line if you already have it, or let it go find the line itself.
        int read_comets_catalog(CelestialObject** cels, int max);
        unsigned int load_exoplanets_from_tap(bool stars_only = false);         // If stars_only, just verify stars/add new stars don't attempt planets.
        Star* resolve_saved_host(const std::string& name, unsigned int max, ExactStarSearchIndex* lookup);
        int read_exoplanets_catalog(CelestialObject** cels, int max);           // Old method requiring manual download
        static void reconcile_exoplanet_inclinations(Star* host_star, const std::vector<Planet*>& planets, std::vector<double>& pincls, std::vector<double>& pnodes);
        static void dedup_planets(json& planets_array);

        // Internal Catalogs
        int read_starname_dat(CelestialObject** cels);                          // No max because we are not adding stars, only setting names.
        int read_stellar_systems(CelestialObject** objects);
        void read_stellar_exonames();
        int read_star_orbits_dat(CelestialObject** cels, int first_host = 0);
        int read_local_planets(CelestialObject** cels, int max, CelestialObject* must_orbit = nullptr, CelestialObject* mustnt_orbit = nullptr);

        // Gaia Astrometry
        int apply_gaia_astrometry(CelestialObject** cels);
        int apply_pastel_temperatures(CelestialObject** cels);

        // Condensed star catalog
        std::string get_condensed_starcat_name();
        int write_condensed_star_cat(ConsBins cb);
        int read_condensed_star_cat();
        static std::string format_condensed_star_line(Star* star, bool extensions = true);
        bool bake_condensed_star_orbits();
        static inline bool condensed_star_orbits_loaded = false;
        static void read_field_onebased(const char* buffer, size_t start, int end, char* out);

    protected:
        virtual bool fetch_stellar_catalog_json(const std::string& url, const std::string& form, json& result);
        void apply_exoplanet_names(const std::map<int, std::vector<int>>& planet_celids,
            const ExactStarSearchIndex *lookup = nullptr);
        bool worth_searching(std::string star_name);
        void write_condensed_star_cat_line(FILE *fp, Star *s);

        // Helpers for load_exoplanets_from_tap: one TAP row (or cache line) into an ExoRow, then
        // resolve/create the host star and the planet. Separate so that the same derivation runs
        // whether the data came off the wire or out of the derived caches.
        static ExoRow exorow_from_json(const json& row, bool* ok);
        static void exorow_write_line(FILE* fp, const ExoRow& row);
        static bool exorow_read_line(FILE* fp, ExoRow& row);
        static bool exorow_has_position(const ExoRow& row);
        static std::map<std::string, ExoRow> read_exoplanet_host_positions(const char* path);
        static bool apply_exoplanet_host_position(ExoRow& row, const std::map<std::string, ExoRow>& positions);
        static bool accept_exoplanet_source(json& row, bool from_nasa);
        static void merge_exoplanet_metallicity(json& destination, const json& source);
        static void merge_exoplanet_solution(json& destination, const json& source);
        static void apply_exoplanet_metallicity(const ExoRow& row, Star* host);
        Star* resolve_or_create_exostar(const ExoRow& row, bool loaded_starsonly, bool* was_new,
            ExactStarSearchIndex *lookup = nullptr);
        bool add_exoplanet_from_row(const ExoRow& row, Star* host_star, std::map<int, std::vector<int>>& planet_celids, unsigned int& result, ExactStarSearchIndex* lookup = nullptr);

    private:
        std::unordered_map<std::string, std::vector<PastelMeasurement>> pastel_entries;
        void apply_exoplanet_environment(Planet& planet, const std::string& designation);
        bool exoplanet_environments_loaded = false;
        std::map<std::string, json> exoplanet_environments;
        bool abundance_catalogs_loaded = false;
        std::vector<json> abundance_catalogs;
        std::map<std::string, std::vector<std::pair<size_t, size_t>>> abundance_lookup;
        std::set<uint64_t> duplicate_abundance_hips, duplicate_abundance_hds, duplicate_abundance_gaia;
        // Keep the host and planet passes on one snapshot, including after a failed refresh.
        bool exoplanet_tap_attempted = false;
        json exoplanet_tap_catalog = json::array();
        std::map<std::string, json> exoplanet_status_catalogs;
    };
}

#endif
