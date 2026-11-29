#ifndef _Constellation
#define _Constellation

#include "star.h"

#define ConsBins std::map<Constellation*, std::map<int, std::map<char, std::vector<Star*>>>>

namespace alienorum
{
    class ConsBoundary
    {
        public:
        double RA = 0;                  // RADIANS
        double decl = 0;                // RADIANS
    };

    class ConsLine
    {
        public:
        Star *a = nullptr, *b = nullptr;
        std::string starnamea, starnameb;
    };

    class Constellation
    {
        public:
        Point vantage;
        std::string name, vantage_name, genitive, abbrev;
        bool vantage_resolved = false;
        std::vector<ConsLine> lines;
        std::vector<ConsBoundary> bounds;
        std::map<int, Star*> Bayer_stars;               // 0 = alpha, 1 = beta, etc.
        std::map<int, Star*> Flamsteed_stars;
        std::map<int, Star*> Gould_stars;
        double RA_center;               // RADIANS
        double decl_center;
        void build_constellation_perimeter();           // Run this after load to translate the catalog's RA ordering into a perimeter order.
        // RADIANS
    };
}

using namespace alienorum;

extern int num_reg_cons;
extern std::vector<Constellation> constellations;
bool is_reference_vantage(const std::string& name);
Constellation* identify_cons_from_coords(double RA, double Decl);
Constellation* identify_designated_cons_of_star(const Star* star);
Constellation* identify_cons_of_star(Star* s);
char get_color_code_from_temp(double tempK);
ConsBins fill_alienorum_ids();
Star* catalog_id_primary(Star& star);
void assign_catalog_component_ids(Star& primary);
void restore_catalog_component_ids();
extern Constellation *cons4lbl;

#endif

