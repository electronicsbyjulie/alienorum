#include <array>
#include <cmath>
#include <set>
#include <vector>
#include <sstream>
#include <fstream>
#include <mutex>
#include "alienorumid.h"
#include "cat.h"
#include "cons.h"
#include "serial.h"

int num_reg_cons = 0;
std::vector<Constellation> constellations;
Constellation *cons4lbl = nullptr;

// Helper to calculate true angular distance between two points on the celestial sphere
double get_angular_distance(const ConsBoundary& a, const ConsBoundary& b) 
{
    double d_ra = a.RA - b.RA;
    
    // Normalize the RA wrap-around seam so distances aren't exaggerated across 0 hours
    while (d_ra < -_pi) d_ra += 2.0 * _pi;
    while (d_ra > _pi) d_ra -= 2.0 * _pi;
    
    // Scale RA by the cosine of the average declination to get true physical distance
    double avg_dec = (a.decl + b.decl) / 2.0;
    d_ra *= cos(avg_dec);
    
    double d_dec = a.decl - b.decl;
    
    // Pythagorean distance using the scaled coordinates
    return sqrt(d_ra * d_ra + d_dec * d_dec);
}

// Run this ONCE per constellation after loading your catalog 
// to convert the raw data into a properly ordered line loop
void Constellation::build_constellation_perimeter()
{
    const std::vector<ConsBoundary>& raw_bounds = bounds;
    if (raw_bounds.size() < 3) return;

    std::vector<ConsBoundary> perimeter;
    std::vector<ConsBoundary> unvisited = raw_bounds;

    // Start anywhere (e.g., the first point in the list)
    perimeter.push_back(unvisited.front());
    unvisited.erase(unvisited.begin());

    RA_center = perimeter[0].RA;
    decl_center = perimeter[0].decl;
    int ra_dec_div = 2;
    double ra_dec_mul, ra_dec_mul_1;
    double new_ra, new_decl;

    // Walk from point to nearest point
    while (!unvisited.empty()) 
    {
        if (abort_load) return;
        const ConsBoundary& current = perimeter.back();

        auto nearest_it = unvisited.begin();
        double min_dist = get_angular_distance(current, *nearest_it);

        // Find the closest remaining vertex
        for (auto it = unvisited.begin() + 1; it != unvisited.end(); ++it) 
        {
            double dist = get_angular_distance(current, *it);
            if (dist < min_dist) 
            {
                min_dist = dist;
                nearest_it = it;
            }
        }

        // Add the nearest vertex to our perimeter and remove it from the unvisited list
        perimeter.push_back(*nearest_it);
        unvisited.erase(nearest_it);

        new_ra = perimeter.back().RA;
        new_decl = perimeter.back().decl;

        if (new_ra < RA_center - _pi) new_ra += _pi*2;
        else if (new_ra > RA_center + _pi) new_ra -= _pi*2;

        ra_dec_mul = 1.0/ra_dec_div;
        ra_dec_mul_1 = 1.0 - ra_dec_mul;
        RA_center = ra_dec_mul_1 * RA_center + ra_dec_mul * new_ra;
        decl_center = ra_dec_mul_1 * decl_center + ra_dec_mul * new_decl;
        ra_dec_div++;
    }

    bounds = perimeter;
}

// Helper algorithm to determine if a celestial point lies within a constellation polygon.
// Implemented using a robust spherical winding-number technique.
// Robust spherical polygon inclusion test using angle summation (winding number).
// Returns true if the point (s_ra, s_decl) lies inside the polygon defined by bounds.
bool might_star_be_maybe_in_constellation(double s_ra, double s_decl, const std::vector<ConsBoundary>& bounds)
{
    // Convert the test point to a 3D unit vector.
    double cos_decl = cos(s_decl);
    double x0 = cos_decl * cos(s_ra);
    double y0 = cos_decl * sin(s_ra);
    double z0 = sin(s_decl);
    double sum_angle = 0.0;
    int n = bounds.size();
    if (n < 3) return false;

    const auto direction_to = [&](const ConsBoundary& boundary) -> std::array<double, 3>
    {
        const double cos_boundary_decl = cos(boundary.decl);
        const double x = cos_boundary_decl * cos(boundary.RA) - x0;
        const double y = cos_boundary_decl * sin(boundary.RA) - y0;
        const double z = sin(boundary.decl) - z0;
        const double length = sqrt(x * x + y * y + z * z);
        if (length == 0.0) return {};
        return {x / length, y / length, z / length};
    };

    // Adjacent edges share a vertex, so reuse its normalized direction.
    const auto first = direction_to(bounds.front());
    auto previous = first;
    for (int i = 1; i <= n; ++i)
    {
        const auto [v1x, v1y, v1z] = previous;
        previous = i < n ? direction_to(bounds[i]) : first;
        const auto [v2x, v2y, v2z] = previous;
        if ((v1x == 0.0 && v1y == 0.0 && v1z == 0.0) ||
            (v2x == 0.0 && v2y == 0.0 && v2z == 0.0)) continue;

        // Compute the angle between the two vectors.
        double dot = v1x * v2x + v1y * v2y + v1z * v2z;
        if (dot > 1.0) dot = 1.0;
        if (dot < -1.0) dot = -1.0;
        double angle = acos(dot);
        // Determine the sign of the angle using cross product direction.
        double cx = v1y * v2z - v1z * v2y;
        double cy = v1z * v2x - v1x * v2z;
        double cz = v1x * v2y - v1y * v2x;
        double sign = (cx * x0 + cy * y0 + cz * z0) >= 0.0 ? 1.0 : -1.0;
        sum_angle += sign * angle;
    }
    // Inside if absolute winding sum exceeds pi.
    return fabs(sum_angle) > _pi;
}

static const char* reference_constellation_abbreviation(double ra, double dec)
{
    if (!std::isfinite(ra) || !std::isfinite(dec) || std::abs(dec) > half_pi) return nullptr;
    struct BoundaryStrip
    {
        double first_hour, last_hour, minimum_declination;
        std::string abbreviation;
    };
    static std::mutex mutex;
    static std::vector<BoundaryStrip> strips;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (strips.empty())
        {
            std::ifstream input("catalogs/constellation_lookup.dat");
            for (std::string line; std::getline(input, line);)
            {
                BoundaryStrip row;
                std::istringstream fields(line);
                if (fields >> row.first_hour >> row.last_hour >> row.minimum_declination >> row.abbreviation)
                    strips.push_back(std::move(row));
            }
            if (strips.empty()) return nullptr;
        }
    }
    constexpr double b1875 = (2433282.42345905 - 75 * 365.242198781 - 2451545.0) / 365.25;
    double zeta, z, theta;
    get_Earth_precession_angles(0, b1875, zeta, z, theta);
    const Point point = apply_precession_rotation(Point::from_ra_dec(ra, dec, 1), zeta, z, theta);
    const double hours = std::fmod(std::atan2(-point.x, point.z) * 12 / _pi + 24, 24);
    const double degrees = std::atan2(point.y, std::hypot(point.x, point.z)) * fiftyseven;
    for (const auto& row : strips)
    {
        if (hours >= row.first_hour && hours < row.last_hour && degrees >= row.minimum_declination)
            return row.abbreviation.c_str();
    }
    return nullptr;
}

Constellation *identify_cons_from_coords(double RA, double Decl)
{
    if (!std::isfinite(RA) || !std::isfinite(Decl) || std::abs(Decl) > half_pi) return nullptr;
    if (const auto* abbreviation = reference_constellation_abbreviation(RA, Decl))
    {
        for (auto& constellation : constellations)
            if ((constellation.vantage_name == "Sun" || is_reference_vantage(constellation.vantage_name)) &&
                !strcasecmp(constellation.abbrev.c_str(), abbreviation)) return &constellation;
    }
    Constellation* result = nullptr;
    double best = 1e29;

    for (auto& cons : constellations) 
    {
        if (cons.bounds.empty()) continue;              // Safety check

        // Filter by constellation distance.
        // Calculate the RA distance between the star and the constellation center
        double d_ra = fabs(RA - cons.RA_center);
        if (d_ra > _pi) d_ra = 2.0 * _pi - d_ra; 

        // If the center is more than 90 degrees away,
        // it's impossible for the star to be inside it. Skip it.
        if (d_ra > half_pi) continue;

        if (might_star_be_maybe_in_constellation(RA, Decl, cons.bounds)) 
        {
            double d_decl = fabs(Decl - cons.decl_center);
            double r = sqrt(d_ra*d_ra+d_decl*d_decl);

            if (r < best)
            {
                result = &cons;
                best = r;
            }
        }
    }

    if (result) return result;

    // The Polar Fallback: If the star didn't fit into any closed polygon,
    // assume it must be in the polar caps where the 2D projection breaks down.

    Constellation* polar = nullptr;
    double extreme = 0;
    for (auto& candidate : constellations)
    {
        double min_ra = 2 * _pi, max_ra = 0;
        for (const auto& boundary : candidate.bounds)
        {
            min_ra = std::min(min_ra, boundary.RA);
            max_ra = std::max(max_ra, boundary.RA);
        }
        if (max_ra - min_ra < _pi) continue;
        for (const auto& boundary : candidate.bounds)
        {
            const double score = boundary.decl * (Decl >= 0 ? 1 : -1);
            if (score > extreme)
            {
                polar = &candidate;
                extreme = score;
            }
        }
    }
    if (polar) return polar;

    return nullptr;
}

Constellation* identify_designated_cons_of_star(const Star* star)
{
    if (!star) return nullptr;
    const auto match = [](const std::string& abbreviation) -> Constellation*
    {
        if (abbreviation.empty()) return nullptr;
        for (auto& cons : constellations)
        {
            if (is_reference_vantage(cons.vantage_name) &&
                !strcasecmp(abbreviation.c_str(), cons.abbrev.c_str())) return &cons;
        }
        return nullptr;
    };
    const auto designation = [&](const std::string& name) -> Constellation*
    {
        std::istringstream words(name);
        std::string word;
        words >> word;
        if (word.size() > 3)
        {
            if (Constellation* cons = match(word.substr(word.size() - 3))) return cons;
        }
        // The remaining words contain the constellation and any component suffix.
        while (words >> word)
        {
            if (Constellation* cons = match(word)) return cons;
        }
        return nullptr;
    };

    if (Constellation* cons = designation(star->Flamsteed)) return cons;
    if (star->FlamsteedNo > 0)
    {
        if (Constellation* cons = match(star->constellation)) return cons;
    }
    if (Constellation* cons = designation(star->Bayer)) return cons;
    if (star->BayerGrkno >= 0)
    {
        if (Constellation* cons = match(star->constellation)) return cons;
    }
    if (Constellation* cons = designation(star->alienorumid)) return cons;
    return match(star->Gouldcons);
}

Constellation *identify_cons_of_star(Star *s)
{
    Constellation* result = nullptr;
    double best = 1e29;

    for (auto& cons : constellations) 
    {
        if (cons.bounds.empty()) continue;              // Safety check

        if (s->constellation[0] && !strcasecmp(s->constellation, cons.abbrev.c_str())) return &cons;
        if (s->Gouldcons[0] && !strcasecmp(s->Gouldcons, cons.abbrev.c_str())) return &cons;

        // Filter by constellation distance.
        // Calculate the RA distance between the star and the constellation center
        double d_ra = fabs(s->right_ascension - cons.RA_center);
        if (d_ra > _pi) d_ra = 2.0 * _pi - d_ra; 

        // If the center is more than 90 degrees away,
        // it's impossible for the star to be inside it. Skip it.
        if (d_ra > half_pi) continue;

        if (might_star_be_maybe_in_constellation(s->right_ascension, s->declination, cons.bounds)) 
        {
            double d_decl = fabs(s->declination - cons.decl_center);
            double r = sqrt(d_ra*d_ra+d_decl*d_decl);

            if (r < best)
            {
                result = &cons;
                best = r;
            }
        }
    }

    if (result) return result;

    // The Polar Fallback: If the star didn't fit into any closed polygon,
    // assume it must be in the polar caps where the 2D projection breaks down.

    Constellation* polar = nullptr;
    double extreme = 0;
    for (auto& candidate : constellations)
    {
        double min_ra = 2 * _pi, max_ra = 0;
        for (const auto& boundary : candidate.bounds)
        {
            min_ra = std::min(min_ra, boundary.RA);
            max_ra = std::max(max_ra, boundary.RA);
        }
        if (max_ra - min_ra < _pi) continue;
        for (const auto& boundary : candidate.bounds)
        {
            const double score = boundary.decl * (s->declination >= 0 ? 1 : -1);
            if (score > extreme)
            {
                polar = &candidate;
                extreme = score;
            }
        }
    }
    if (polar) return polar;

    // If we reach this point, something is wrong.
    // assert(false);

    // For now...
    std::cerr << "ERROR: " << s->name << " decl=" << (s->declination*fiftyseven) << " failed to identify a constellation." << std::endl;

    return nullptr;
}

char get_color_code_from_temp(double tempK)
{
    if (tempK > 10000) return 'b';
    if (tempK >  7300) return 'c';
    if (tempK >  6000) return 'w';
    if (tempK >  5300) return 'y';
    if (tempK >  3900) return 'o';
    return 'r';
}

void assign_catalog_component_ids(Star& primary)
{
    if (!primary.multisys || primary.get_component() != 'A') return;
    for (char slot = 'B'; slot <= 'Z'; ++slot)
    {
        auto* member = primary.multisys->get_member(slot);
        if (!member || member->deleted || member->multisys != primary.multisys) continue;
        if (has_catalog_hash(member->alienorumid) && valid_alienorum_id(member->alienorumid) &&
            member->alienorumid[member->alienorumid.find_last_of(' ') + 1] == 'x') continue;
        member->alienorumid = primary.alienorumid.empty() ? "" : primary.alienorumid + " " + slot;
    }
}

Star* catalog_id_primary(Star& star)
{
    if (star.get_component() > 'A')
    {
        Star* primary = star.multisys->get_member('A');
        if (primary && !primary->deleted) return primary;
    }
    return &star;
}

void restore_catalog_component_ids()
{
    if (cels[0] && cels[0]->typeclass() == class_star)
    {
        auto* sun = static_cast<Star*>(cels[0]);
        if (is_catalog_sun(*sun)) sun->alienorumid = "-26";
    }
    for (int index = 0; cels[index]; ++index)
    {
        if (!cels[index]->deleted && cels[index]->typeclass() == class_star)
            assign_catalog_component_ids(*static_cast<Star*>(cels[index]));
    }
}

bool is_reference_vantage(const std::string& name)
{
    if (name.empty()) return true;
    if (!cels || !cels[0]) return false;
    if (name == cels[0]->name) return true;
    if (cels[0]->typeclass() != class_star) return false;
    const auto& aliases = static_cast<Star*>(cels[0])->catalog_aliases;
    return std::find(aliases.begin(), aliases.end(), name) != aliases.end();
}
