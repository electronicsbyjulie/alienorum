#include <iostream>
#include <array>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <map>
#include <set>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <iomanip>
#include <sys/stat.h>
#include <cstdint>
#include <tuple>
#include <unordered_set>
#include "../src/classes/cat.h"
#include "../src/classes/star.h"
#include "../src/include/nlohmann/json.hpp"
#include <charconv>
#include <limits>

const double deg_to_rad = _pi / 180;
const double rad_to_deg = 180 / _pi;

struct CrossRefBoundary
{
    double RA;
    double decl;
};

struct ConstellationData
{
    std::string abbrev;
    std::vector<CrossRefBoundary> bounds;
    double RA_center = 0.0;
    double decl_center = 0.0;

    void build_perimeter()
    {
        if (bounds.size() < 3) return;
        std::vector<CrossRefBoundary> perimeter;
        std::vector<CrossRefBoundary> unvisited = bounds;

        perimeter.push_back(unvisited.front());
        unvisited.erase(unvisited.begin());

        RA_center = perimeter[0].RA;
        decl_center = perimeter[0].decl;
        int ra_dec_div = 2;

        while (!unvisited.empty())
        {
            const auto& cur = perimeter.back();
            auto nearest = unvisited.begin();
            double min_d = 1e20;

            for (auto it = unvisited.begin(); it != unvisited.end(); ++it)
            {
                double d_ra = std::fabs(cur.RA - it->RA);
                if (d_ra > _pi) d_ra = 2.0 * _pi - d_ra;
                double d_dec = std::fabs(cur.decl - it->decl);
                double d = d_ra * d_ra + d_dec * d_dec;
                if (d < min_d)
                {
                    min_d = d;
                    nearest = it;
                }
            }

            perimeter.push_back(*nearest);
            unvisited.erase(nearest);

            double new_ra = perimeter.back().RA;
            double new_decl = perimeter.back().decl;
            if (new_ra < RA_center - _pi) new_ra += _pi * 2.0;
            else if (new_ra > RA_center + _pi) new_ra -= _pi * 2.0;

            double mul = 1.0 / ra_dec_div;
            RA_center = (1.0 - mul) * RA_center + mul * new_ra;
            decl_center = (1.0 - mul) * decl_center + mul * new_decl;
            ra_dec_div++;
        }
        bounds = perimeter;
    }
};

std::vector<ConstellationData> g_constellations;
std::unordered_map<std::string, std::string> g_upper_to_standard_cons;

bool point_in_cons(double s_ra, double s_decl, const std::vector<CrossRefBoundary>& bounds)
{
    bool inside = false;
    int n = (int)bounds.size();
    if (n < 3) return false;

    for (int i = 0, j = n - 1; i < n; j = i++)
    {
        double decl_i = bounds[i].decl;
        double decl_j = bounds[j].decl;

        if ((decl_i > s_decl) != (decl_j > s_decl))
        {
            double ra_i = bounds[i].RA - s_ra;
            double ra_j = bounds[j].RA - s_ra;

            while (ra_i <= -_pi) ra_i += 2.0 * _pi;
            while (ra_i >   _pi) ra_i -= 2.0 * _pi;
            while (ra_j <= -_pi) ra_j += 2.0 * _pi;
            while (ra_j >   _pi) ra_j -= 2.0 * _pi;

            if (ra_j - ra_i > _pi) ra_j -= 2.0 * _pi;
            else if (ra_i - ra_j > _pi) ra_i -= 2.0 * _pi;

            double intersect_ra = ra_i + (s_decl - decl_i) / (decl_j - decl_i) * (ra_j - ra_i);

            if (intersect_ra > 0.0 && intersect_ra < _pi)
            {
                inside = !inside;
            }
        }
    }
    return inside;
}

static double safe_stod(const std::string& s, double def = 0.0)
{
    std::string t = trim(s);
    if (t.empty()) return def;
    try
    {
        return std::stod(t);
    }
    catch (...)
    {
        return def;
    }
}

static int safe_stoi(const std::string& s, int def = 0)
{
    std::string t = trim(s);
    if (t.empty()) return def;
    try
    {
        return std::stoi(t);
    }
    catch (...)
    {
        return def;
    }
}

std::string standard_cons_abbrev(const std::string& upper_cons)
{
    std::string up = upper_cons;
    for (char& c : up) c = ::toupper(c);
    if (g_upper_to_standard_cons.find(up) != g_upper_to_standard_cons.end())
    {
        return g_upper_to_standard_cons[up];
    }
    return upper_cons;
}

std::string identify_constellation(double ra_rad, double dec_rad)
{
    std::string best_cons = "";
    double best_dist = 1e29;

    for (const auto& c : g_constellations)
    {
        if (c.bounds.empty()) continue;
        double d_ra = std::fabs(ra_rad - c.RA_center);
        if (d_ra > _pi) d_ra = 2.0 * _pi - d_ra;
        if (d_ra > half_pi) continue;

        if (point_in_cons(ra_rad, dec_rad, c.bounds))
        {
            double d_dec = std::fabs(dec_rad - c.decl_center);
            double dist = d_ra * d_ra + d_dec * d_dec;
            if (dist < best_dist)
            {
                best_dist = dist;
                best_cons = c.abbrev;
            }
        }
    }

    if (!best_cons.empty())
    {
        return standard_cons_abbrev(best_cons);
    }

    return (dec_rad > 0) ? "UMi" : "Oct";
}

struct StarRecord
{
    uint64_t gaia_id = 0;
    std::string tyc = "";
    int hip = 0;
    int hd = 0;
    std::string gliese = "";
    std::string bayer_flam = "";
    std::string gould = "";
    std::string gould_cons = "";
    std::set<std::string> aliases;
    double vmag = 99.0;
    double bv = std::numeric_limits<double>::quiet_NaN();
    double gaia_g = std::numeric_limits<double>::quiet_NaN();
    bool red_giant = false;
    char color = 'w';
    double ra_deg = 0.0;
    double dec_deg = 0.0;
    std::string cons = "";
    std::string catalog_row = "";
    std::string parent_row = "";
    int soles_index = -1;
    bool is_soles = false;
    bool separate_substellar = false;
    bool include = false;
    bool duplicate_gaia = false;
    bool baked_gaia = false;
    bool supporting_primary = false;
    char spectral_class = 0;
    std::string bayer;
    std::optional<alienorum::CatalogReader::PastelEstimate> pastel_temperature;
    bool companion = false;
    int host_idx = -1;
    int gaia_host_idx = -1;
    int primary_idx = -1;

    double estimated_g() const
    {
        if (vmag >= 99 || !(bv > -0.4 && bv < 3.3) || (bv > 1.3 && !red_giant) || vmag < -20)
            return std::numeric_limits<double>::quiet_NaN();
        // Riello et al. (2021), Table C.2. The red end is calibrated on giants.
        return vmag - 0.04749 + bv * (-0.0124 + bv * (-0.2901 + bv * 0.02008));
    }

    double ranking_magnitude() const
    {
        if (std::isfinite(gaia_g)) return gaia_g;
        const double estimate = estimated_g();
        return std::isfinite(estimate) ? estimate : vmag;
    }
};

struct GaiaSource
{
    uint64_t id = 0;
    double ra = NAN;
    double dec = NAN;
    double g = NAN;
    double temperature = NAN;
    double bp_rp = NAN;
    int hip = 0;
    int hd = 0;
    std::string tyc;
    std::set<std::string> aliases;
    uint64_t primary = 0;
    char component = 0;
};

static uint64_t parse_source_id(const std::string& value);
static double read_photometry(std::string value, double ceiling = 99);

static bool read_bright_gaia(const char* path, std::map<uint64_t, GaiaSource>& sources)
{
    std::ifstream input(path);
    std::map<std::string, size_t> columns;
    for (std::string line; std::getline(input, line);)
    {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream row(line);
        std::vector<std::string> fields;
        for (std::string value; std::getline(row, value, '\t');) fields.push_back(trim(value));
        if (columns.empty())
        {
            for (size_t i = 0; i < fields.size(); ++i) columns.emplace(fields[i], i);
            for (const auto* column : {"source_id", "ra", "dec", "phot_g_mean_mag"})
                if (!columns.count(column)) return false;
            continue;
        }
        const auto field = [&](const char* column)
        {
            const auto found = columns.find(column);
            return found != columns.end() && found->second < fields.size() ? fields[found->second] : std::string();
        };
        GaiaSource source;
        source.id = parse_source_id(field("source_id"));
        source.ra = read_photometry(field("ra"), 360);
        source.dec = read_photometry(field("dec"), 91);
        source.g = read_photometry(field("phot_g_mean_mag"));
        if (!source.id || !std::isfinite(source.ra) || source.ra < 0 ||
            !std::isfinite(source.dec) || std::abs(source.dec) > 90 || !std::isfinite(source.g))
            return false;
        if (source.g >= 10) continue;
        source.temperature = read_photometry(field("teff_gspphot"), 200000);
        source.bp_rp = read_photometry(field("bp_rp"));
        if (!std::isfinite(source.bp_rp))
            source.bp_rp = read_photometry(field("phot_bp_mean_mag")) - read_photometry(field("phot_rp_mean_mag"));
        source.hip = safe_stoi(field("hip"), safe_stoi(field("HIP")));
        source.hd = safe_stoi(field("hd"), safe_stoi(field("HD")));
        source.tyc = field("tyc");
        std::istringstream alias_list(field("aliases"));
        for (std::string alias; std::getline(alias_list, alias, '|');)
        {
            alias = trim(alias);
            if (!alias.empty()) source.aliases.insert(std::move(alias));
        }
        source.primary = parse_source_id(field("primary_source_id"));
        const std::string component = field("component");
        if (source.primary && component.size() == 1 && component.front() >= 'B' && component.front() <= 'Z')
            source.component = component.front();
        if (!sources.emplace(source.id, std::move(source)).second) return false;
    }
    return !sources.empty();
}

static uint64_t parse_source_id(const std::string& value)
{
    const auto number = trim(value);
    uint64_t result = 0;
    const char* end = number.data() + number.size();
    const auto parsed = std::from_chars(number.data(), end, result);
    return parsed.ptr == end && parsed.ec == std::errc() ? result : 0;
}

static double read_photometry(std::string value, double ceiling)
{
    value = trim(value);
    if (!value.empty() && value.back() == '?') value.pop_back();
    if (!value.empty())
    {
        try
        {
            size_t length = 0;
            const double magnitude = std::stod(value, &length);
            if (length == value.size() && std::isfinite(magnitude) && magnitude < ceiling)
                return magnitude;
        }
        catch (const std::exception&) {}
    }
    return std::numeric_limits<double>::quiet_NaN();
}

static void read_gaia_export(const char* path, std::unordered_map<uint64_t, double>& magnitudes,
    std::unordered_map<int, uint64_t>& hip_to_gaia)
{
    std::ifstream input(path);
    size_t source = std::string::npos, g = std::string::npos, hip = std::string::npos;
    for (std::string line; std::getline(input, line);)
    {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream row(line);
        std::vector<std::string> fields;
        for (std::string value; std::getline(row, value, '\t');) fields.push_back(trim(value));
        if (source == std::string::npos)
        {
            for (size_t col = 0; col < fields.size(); ++col)
            {
                if (fields[col] == "source_id") source = col;
                if (fields[col] == "phot_g_mean_mag") g = col;
                if (fields[col] == "HIP" || fields[col] == "hip") hip = col;
            }
            continue;
        }
        if (fields.size() <= source) continue;
        const uint64_t id = parse_source_id(fields[source]);
        if (!id) continue;
        if (hip < fields.size())
        {
            const int catalog_number = safe_stoi(fields[hip]);
            if (catalog_number > 0) hip_to_gaia.try_emplace(catalog_number, id);
        }
        if (g < fields.size())
        {
            const double magnitude = read_photometry(fields[g]);
            if (std::isfinite(magnitude)) magnitudes.insert_or_assign(id, magnitude);
        }
    }
}

static void add_alias(StarRecord& record, const char* catalog, const std::string& value)
{
    const auto alias = trim(value);
    if (!alias.empty()) record.aliases.emplace(std::string(catalog) + ':' + alias);
}

static void collect_aliases(StarRecord& record)
{
    if (record.hip) add_alias(record, "HIP", std::to_string(record.hip));
    if (record.hd) add_alias(record, "HD", std::to_string(record.hd));
    add_alias(record, "TYC", record.tyc);
    add_alias(record, "Gliese", record.gliese);
    add_alias(record, "Bayer/Flamsteed", record.bayer_flam);
    if (!record.gould.empty())
        add_alias(record, "Gould", record.gould + " " +
            (record.gould_cons.empty() ? record.cons : record.gould_cons));
}

static void bake_pastel_temperature(std::string& row, const alienorum::CatalogReader::PastelEstimate& measurement)
{
    std::string kelvin = std::to_string(measurement.representative.kelvin);
    kelvin.resize(6, ' ');
    if (row.size() < 655) row.resize(655, ' ');
    row.replace(268, 6, kelvin);

    nlohmann::json parameters = nlohmann::json::object();
    const auto position = row.find(" PAR1 ", 655);
    size_t length = 0;
    if (position != std::string::npos)
    {
        std::istringstream tail(row.substr(position + 6));
        std::string value;
        if (!(tail >> std::quoted(value))) return;
        auto decoded = nlohmann::json::parse(value, nullptr, false);
        if (!decoded.is_object()) return;
        parameters = std::move(decoded);
        const auto end = tail.tellg();
        length = end < 0 ? row.size() - position : 6 + static_cast<size_t>(end);
    }
    parameters["pastel_temperature"] =
    {
        {"reference", measurement.representative.reference}, {"uncertainty_k", measurement.representative.error},
        {"lower_k", measurement.lower}, {"upper_k", measurement.upper}, {"publications", measurement.publications}
    };
    std::ostringstream extension;
    extension << " PAR1 " << std::quoted(parameters.dump());
    row.replace(position == std::string::npos ? 655 : position, length, extension.str());
}

static void write_cross_ref_cell(std::ostream& stream, std::string_view cell, size_t width, bool numeric)
{
    const std::string padding(width > cell.size() ? width - cell.size() : 0, ' ');
    if (numeric) stream << padding;
    if (cell.find('\t') == std::string_view::npos)
        stream << cell;
    else
        for (const char ch : cell) stream.put(ch == '\t' ? ' ' : ch);
    if (!numeric) stream << padding;
    stream.put(' ');
}

int main(int argc, char** argv)
{
    const char* gaia_path = "catalogs/GaiaDR3/bright_sources.tsv";
    for (int argument = 1; argument < argc; ++argument)
    {
        if (std::string_view(argv[argument]).rfind("--", 0) == 0)
        {
            std::cerr << "Unknown option: " << argv[argument] << '\n';
            return 1;
        }
        gaia_path = argv[argument];
    }
    alienorum::CatalogReader reader;
    const size_t pastel_count = reader.read_PASTEL_catalog();
    std::map<uint64_t, GaiaSource> bright_gaia;
    if (!read_bright_gaia(gaia_path, bright_gaia))
    {
        std::cerr << "Supply an all-sky Gaia G < 10 TSV with source_id, ra, dec and phot_g_mean_mag: "
            << gaia_path << '\n';
        return 1;
    }
    std::cout << "Loaded " << bright_gaia.size() << " Gaia sources with G < 10." << std::endl;
    std::cout << "Starting Alienorum cross-reference and catalog generator (magnitude < 10.0)..." << std::endl;
    // 1. Initialize blackbody BV correction
    bv_correction = std::log(blackbody_flux(sun_temp, V_band) / blackbody_flux(sun_temp, B_band)) * invlogmagnbase - 0.65;

    // 2. Load standard constellation abbreviations from consline.dat
    std::ifstream cl_in("consline.dat");
    if (cl_in.is_open())
    {
        std::string line;
        while (std::getline(cl_in, line))
        {
            if (line.size() > 1 && line[0] == '~')
            {
                size_t comma = line.find(',');
                if (comma != std::string::npos)
                {
                    std::string abbrev = trim(line.substr(1, comma - 1));
                    std::string up = abbrev;
                    for (char& c : up) c = ::toupper(c);
                    g_upper_to_standard_cons[up] = abbrev;
                }
            }
        }
        cl_in.close();
    }
    g_upper_to_standard_cons["SER1"] = "Ser";
    g_upper_to_standard_cons["SER2"] = "Ser";
    g_upper_to_standard_cons["SER"] = "Ser";

    // 3. Load constellation boundaries
    std::ifstream cbd_in("catalogs/CBD/bound_20.dat");
    if (!cbd_in.is_open())
    {
        std::cerr << "Failed to open catalogs/CBD/bound_20.dat" << std::endl;
        return 1;
    }

    std::map<std::string, ConstellationData> cons_map;
    std::string line;
    while (std::getline(cbd_in, line))
    {
        if (line.size() < 28) continue;
        double ra = safe_stod(line.substr(0, 11)) * deg_to_rad;
        double dec = safe_stod(line.substr(12, 11)) * deg_to_rad;
        std::string cst = trim(line.substr(24, 4));
        cons_map[cst].abbrev = cst;
        cons_map[cst].bounds.push_back({ra, dec});
    }
    cbd_in.close();

    for (auto& pair : cons_map)
    {
        pair.second.build_perimeter();
        g_constellations.push_back(pair.second);
    }
    std::cout << "Loaded " << g_constellations.size() << " constellations with perimeters." << std::endl;

    // 4. Load Gaia DR3 IDs from HGCA (catalogs/GAIA/catalog.dat)
    std::unordered_map<int, uint64_t> hip_to_gaia;
    std::ifstream hgca_in("catalogs/GAIA/catalog.dat");
    if (hgca_in.is_open())
    {
        while (std::getline(hgca_in, line))
        {
            if (line.empty()) continue;
            std::stringstream ss(line);
            std::string hip_s, src_s;
            if (std::getline(ss, hip_s, '|') && std::getline(ss, src_s, '|'))
            {
                int hip = safe_stoi(hip_s);
                try
                {
                    uint64_t src = std::stoull(trim(src_s));
                    hip_to_gaia[hip] = src;
                }
                catch (...) {}
            }
        }
        hgca_in.close();
        std::cout << "Loaded " << hip_to_gaia.size() << " Gaia DR3 mappings from HGCA." << std::endl;
    }

    std::unordered_map<uint64_t, double> gaia_magnitudes;
    for (const char* path : {"catalogs/GAIA/Gaia_DR3.tsv", "catalogs/Gaia/Gaia_DR3.tsv",
        "catalogs/GaiaDR3/photometry.tsv"})
        read_gaia_export(path, gaia_magnitudes, hip_to_gaia);
    for (const auto& [id, source] : bright_gaia)
    {
        gaia_magnitudes.insert_or_assign(id, source.g);
        if (source.hip) hip_to_gaia.insert_or_assign(source.hip, id);
    }
    std::cout << "Loaded " << gaia_magnitudes.size() << " Gaia G magnitudes from local exports." << std::endl;
    const auto apply_gaia = [&](StarRecord& record)
    {
        if (!record.gaia_id)
        {
            const auto source = hip_to_gaia.find(record.hip);
            if (source != hip_to_gaia.end()) record.gaia_id = source->second;
        }
        const auto magnitude = gaia_magnitudes.find(record.gaia_id);
        if (magnitude != gaia_magnitudes.end()) record.gaia_g = magnitude->second;
    };

    // 5. Load soles_alienorum.dat
    std::vector<std::string> soles_lines;
    std::ifstream soles_in("catalogs/soles_alienorum.dat");
    if (!soles_in.is_open())
    {
        std::cerr << "Failed to open catalogs/soles_alienorum.dat" << std::endl;
        return 1;
    }
    while (std::getline(soles_in, line))
    {
        soles_lines.push_back(line);
    }
    soles_in.close();
    std::cout << "Read " << soles_lines.size() << " lines from soles_alienorum.dat." << std::endl;

    // Parse soles stars
    std::vector<StarRecord> all_stars;
    std::unordered_map<int, int> hip_to_record_idx;
    std::unordered_map<int, int> hd_to_record_idx;
    std::unordered_map<std::string, int> orig_host_to_star_idx;

    for (size_t i = 0; i < soles_lines.size(); i++)
    {
        const std::string& l = soles_lines[i];
        if (l.empty() || l[0] == '#') continue;

        StarRecord rec;
        rec.soles_index = (int)i;
        rec.is_soles = true;

        rec.catalog_row = trim(l.substr(0, 14));
        if (rec.catalog_row != std::to_string(all_stars.size() + 1))
        {
            std::cerr << "Rebuild the numbered star catalog in the app first.\n";
            return 1;
        }
        rec.parent_row = l.size() >= 300 ? trim(l.substr(286, 14)) : "";
        rec.companion = !rec.parent_row.empty();

        std::string star_name = (l.size() >= 54) ? trim(l.substr(15, 39)) : "";
        add_alias(rec, "name", star_name);
        if (l.size() >= 467)
        {
            add_alias(rec, "HR", l.substr(127, 6));
            add_alias(rec, "SB9", l.substr(134, 6));
            add_alias(rec, "Bonn", l.substr(438, 14));
            add_alias(rec, "WD", l.substr(455, 12));
        }
        if (const auto start = l.find(" ALS1 ", 655); start != std::string::npos)
        {
            std::istringstream aliases(l.substr(start + 6));
            while (aliases >> std::ws && aliases.peek() == '"')
            {
                std::string alias;
                if (!(aliases >> std::quoted(alias))) break;
                add_alias(rec, "alias", alias);
            }
        }
        double ra_deg = safe_stod(l.substr(55, 2)) * 15.0 + safe_stod(l.substr(58, 2)) * (15.0 / 60.0) + safe_stod(l.substr(61, 4)) * (15.0 / 3600.0);
        int sgndecl = (l[66] == '-') ? -1 : 1;
        double dec_deg = sgndecl * (safe_stod(l.substr(67, 2)) + safe_stod(l.substr(70, 2)) / 60.0 + safe_stod(l.substr(73, 2)) / 3600.0);

        rec.ra_deg = ra_deg;
        rec.dec_deg = dec_deg;
        rec.vmag = safe_stod(l.substr(76, 6), 99.0);
        if (!std::isfinite(rec.vmag)) rec.vmag = 99;
        const char spectrum = l[83];
        rec.spectral_class = spectrum;
        rec.bayer = trim(l.substr(145, 7));
        rec.red_giant = spectrum == 'M' && l.substr(83, 15).find("III") != std::string::npos;
        const double mass = l.size() > 244 ? safe_stod(l.substr(244, 11), 0.0) : 0.0;
        rec.separate_substellar = alienorum::CatalogReader::spectral_catalog_color(spectrum) == 'p' ||
            (mass > 0 && mass < .075);

        rec.bv = read_photometry(l.substr(99, 6));
        double bv = std::isfinite(rec.bv) ? rec.bv : 0.65;
        double tempK = Star::temperature_from_BV(bv);
        rec.color = get_color_code_from_temp(tempK);

        // Identifiers from soles_alienorum.dat
        std::string hd_s = trim(l.substr(113, 6));
        if (!hd_s.empty()) rec.hd = safe_stoi(hd_s);
        std::string hip_s = trim(l.substr(120, 6));
        if (!hip_s.empty()) rec.hip = safe_stoi(hip_s);

        if (l.size() >= 552 && l.compare(468, 3, "SC2") == 0)
        {
            rec.gaia_id = parse_source_id(l.substr(513, 20));
            rec.baked_gaia = rec.gaia_id != 0;
            if (rec.gaia_id) rec.gaia_g = read_photometry(l.substr(534, 18));
        }
        apply_gaia(rec);

        // Gliese
        std::string gl_s = (l.size() >= 168) ? trim(l.substr(153, 15)) : "";
        if (gl_s.rfind("GJ ", 0) == 0) gl_s = trim(gl_s.substr(3));
        rec.gliese = gl_s;

        // Bayer & Flamsteed
        int flam_no = (l.size() >= 145) ? safe_stoi(l.substr(141, 4)) : 0;
        std::string bayer_s = (l.size() >= 152) ? trim(l.substr(145, 7)) : "";

        // Constellation: preserve existing abbreviation if present
        const auto abbreviation = l.find(" CON1 ", 655);
        if (abbreviation != std::string::npos)
        {
            std::istringstream fields(l.substr(abbreviation + 6));
            std::string code;
            if (fields >> std::quoted(code)) rec.cons = standard_cons_abbrev(code);
        }
        if (rec.cons.empty())
            rec.cons = identify_constellation(rec.ra_deg * deg_to_rad, rec.dec_deg * deg_to_rad);

        // Format Bayer_Flamsteed
        if (flam_no > 0 && !bayer_s.empty())
        {
            char bf_buf[64];
            snprintf(bf_buf, sizeof(bf_buf), "%2d %-11s", flam_no, bayer_s.c_str());
            rec.bayer_flam = bf_buf;
        }
        else if (flam_no > 0)
        {
            char bf_buf[64];
            snprintf(bf_buf, sizeof(bf_buf), "%2d     %-3s", flam_no, rec.cons.c_str());
            rec.bayer_flam = bf_buf;
        }
        else if (!bayer_s.empty())
        {
            char bf_buf[64];
            snprintf(bf_buf, sizeof(bf_buf), "   %-11s", bayer_s.c_str());
            rec.bayer_flam = bf_buf;
        }

        // Gould
        int gould_no = (l.size() >= 173) ? safe_stoi(l.substr(169, 4)) : 0;
        std::string gould_c = (l.size() >= 176) ? trim(l.substr(173, 3)) : "";
        if (gould_no > 0)
        {
            rec.gould = std::to_string(gould_no);
            if (!gould_c.empty() && gould_c != rec.cons)
            {
                rec.gould_cons = standard_cons_abbrev(gould_c);
            }
        }

        int idx = (int)all_stars.size();
        all_stars.push_back(rec);

        if (rec.hip > 0) hip_to_record_idx[rec.hip] = idx;
        if (rec.hd > 0) hd_to_record_idx[rec.hd] = idx;
        if (!rec.catalog_row.empty())
        {
            orig_host_to_star_idx[rec.catalog_row] = idx;
        }
    }
    std::cout << "Parsed " << all_stars.size() << " stars from soles_alienorum.dat." << std::endl;

    // 6. Ingest Tycho catalog (catalogs/Hipparcos/tyc_main.dat)
    std::ifstream tyc_in("catalogs/Hipparcos/tyc_main.dat");
    if (!tyc_in.is_open())
    {
        std::cerr << "Failed to open catalogs/Hipparcos/tyc_main.dat" << std::endl;
        return 1;
    }

    size_t tyc_matched = 0;
    size_t tyc_added = 0;
    while (std::getline(tyc_in, line))
    {
        if (line.size() < 76) continue;
        const double vmag = read_photometry(line.substr(41, 5));

        // Construct TYC ID
        std::string tyc1 = trim(line.substr(2, 4));
        std::string tyc2 = trim(line.substr(7, 5));
        std::string tyc3 = trim(line.substr(13, 1));
        std::string tyc_id = tyc1 + "-" + tyc2 + "-" + tyc3;

        int hip = (line.size() >= 216) ? safe_stoi(line.substr(210, 6)) : 0;
        int hd = (line.size() >= 315) ? safe_stoi(line.substr(309, 6)) : 0;

        double ra_deg = safe_stod(line.substr(51, 12));
        double dec_deg = safe_stod(line.substr(64, 12));

        const double bv = line.size() >= 251 ? read_photometry(line.substr(245, 6)) : NAN;

        // Match existing star
        int matched_idx = -1;
        if (hip > 0 && hip_to_record_idx.find(hip) != hip_to_record_idx.end())
        {
            matched_idx = hip_to_record_idx[hip];
        }
        else if (hd > 0 && hd_to_record_idx.find(hd) != hd_to_record_idx.end())
        {
            matched_idx = hd_to_record_idx[hd];
        }

        if (matched_idx >= 0)
        {
            auto& record = all_stars[matched_idx];
            add_alias(record, "TYC", tyc_id);
            if (hd) add_alias(record, "HD", std::to_string(hd));
            if (hip) add_alias(record, "HIP", std::to_string(hip));
            record.tyc = tyc_id;
            if (!record.hd) record.hd = hd;
            if (!record.hip) record.hip = hip;
            if (record.hip) hip_to_record_idx.try_emplace(record.hip, matched_idx);
            if (std::isfinite(vmag)) record.vmag = vmag;
            if (std::isfinite(bv)) record.bv = bv;
            apply_gaia(record);
            tyc_matched++;
        }
        else
        {
            StarRecord new_rec;
            new_rec.tyc = tyc_id;
            new_rec.hip = hip;
            new_rec.hd = hd;
            if (std::isfinite(vmag)) new_rec.vmag = vmag;
            new_rec.bv = bv;
            apply_gaia(new_rec);
            if (new_rec.ranking_magnitude() >= 10) continue;
            new_rec.ra_deg = ra_deg;
            new_rec.dec_deg = dec_deg;
            new_rec.color = get_color_code_from_temp(Star::temperature_from_BV(std::isfinite(bv) ? bv : 0.65));
            new_rec.cons = identify_constellation(ra_deg * deg_to_rad, dec_deg * deg_to_rad);
            int idx = (int)all_stars.size();
            all_stars.push_back(new_rec);
            if (hip > 0) hip_to_record_idx[hip] = idx;
            if (hd > 0) hd_to_record_idx[hd] = idx;
            tyc_added++;
        }
    }
    tyc_in.close();
    std::cout << "Tycho ingestion: matched " << tyc_matched << " stars, added " << tyc_added << " new stars." << std::endl;

    // 7. Ingest saturated Hipparcos stars (catalogs/Hipparcos/hip_main.dat)
    std::ifstream hip_in("catalogs/Hipparcos/hip_main.dat");
    if (hip_in.is_open())
    {
        size_t hip_added = 0;
        while (std::getline(hip_in, line))
        {
            if (line.size() < 50) continue;
            std::stringstream ss(line);
            std::string token;
            std::vector<std::string> parts;
            while (std::getline(ss, token, '|')) parts.push_back(token);
            if (parts.size() < 6) continue;

            std::string hip_s = trim(parts[1]);
            if (hip_s.empty()) continue;
            int hip = safe_stoi(hip_s);
            if (hip <= 0) continue;
            const double vmag = read_photometry(parts[5]);

            const double bv = parts.size() > 37 ? read_photometry(parts[37]) : NAN;
            if (const auto existing = hip_to_record_idx.find(hip); existing != hip_to_record_idx.end())
            {
                auto& record = all_stars[existing->second];
                if (std::isfinite(vmag)) record.vmag = vmag;
                if (std::isfinite(bv)) record.bv = bv;
            }
            else
            {
                StarRecord new_rec;
                new_rec.hip = hip;
                if (std::isfinite(vmag)) new_rec.vmag = vmag;
                new_rec.bv = bv;
                apply_gaia(new_rec);
                if (new_rec.ranking_magnitude() >= 10) continue;
                if (parts.size() >= 10)
                {
                    std::string ra_s = trim(parts[8]);
                    std::string dec_s = trim(parts[9]);
                    if (!ra_s.empty()) new_rec.ra_deg = safe_stod(ra_s);
                    if (!dec_s.empty()) new_rec.dec_deg = safe_stod(dec_s);
                }
                new_rec.color = get_color_code_from_temp(Star::temperature_from_BV(std::isfinite(bv) ? bv : 0.65));
                new_rec.cons = identify_constellation(new_rec.ra_deg * deg_to_rad, new_rec.dec_deg * deg_to_rad);

                int idx = (int)all_stars.size();
                all_stars.push_back(new_rec);
                hip_to_record_idx[hip] = idx;
                hip_added++;
            }
        }
        hip_in.close();
        std::cout << "Added " << hip_added << " saturated bright Hipparcos stars." << std::endl;
    }

    std::unordered_map<uint64_t, int> gaia_records;
    std::unordered_map<std::string, int> alias_records;
    const auto quality = [](const StarRecord& record)
    {
        return std::make_tuple(record.baked_gaia, record.is_soles, !record.companion);
    };
    for (int index = 0; index < static_cast<int>(all_stars.size()); ++index)
    {
        auto& record = all_stars[index];
        collect_aliases(record);
        for (const auto& alias : record.aliases)
        {
            auto [owner, inserted] = alias_records.try_emplace(alias, index);
            if (!inserted) owner->second = -1;
        }
        if (!record.gaia_id) continue;
        auto [owner, inserted] = gaia_records.try_emplace(record.gaia_id, index);
        if (inserted) continue;
        auto& previous = all_stars[owner->second];
        if (record.is_soles && previous.is_soles)
        {
            if (quality(record) > quality(previous)) owner->second = index;
            continue;
        }
        if (quality(record) > quality(previous))
        {
            record.aliases.merge(previous.aliases);
            previous.duplicate_gaia = true;
            owner->second = index;
        }
        else
        {
            previous.aliases.merge(record.aliases);
            record.duplicate_gaia = true;
        }
    }
    for (const auto& [id, source] : bright_gaia)
    {
        auto found = gaia_records.find(id);
        if (found == gaia_records.end())
        {
            int match = -1;
            bool conflicting_aliases = false;
            const auto consider = [&](const auto& aliases, const auto& alias)
            {
                const auto candidate = aliases.find(alias);
                if (candidate == aliases.end()) return;
                if (candidate->second < 0 || all_stars[candidate->second].gaia_id ||
                    (match >= 0 && match != candidate->second))
                    conflicting_aliases = true;
                else match = candidate->second;
            };
            consider(hip_to_record_idx, source.hip);
            if (!source.tyc.empty()) consider(alias_records, "TYC:" + source.tyc);
            consider(hd_to_record_idx, source.hd);
            for (const auto& alias : source.aliases) consider(alias_records, alias);
            if (match == -1 || conflicting_aliases)
            {
                match = static_cast<int>(all_stars.size());
                StarRecord record;
                record.ra_deg = source.ra;
                record.dec_deg = source.dec;
                record.cons = identify_constellation(source.ra * deg_to_rad, source.dec * deg_to_rad);
                if (std::isfinite(source.temperature) && source.temperature > 0)
                    record.color = get_color_code_from_temp(source.temperature);
                else if (source.bp_rp >= -0.4 && source.bp_rp < 5)
                    record.color = get_color_code_from_temp(Star::temperature_from_BV(source.bp_rp / 1.3));
                all_stars.push_back(std::move(record));
            }
            found = gaia_records.emplace(id, match).first;
        }
        auto& record = all_stars[found->second];
        record.gaia_id = id;
        record.gaia_g = source.g;
        if (!record.hip) record.hip = source.hip;
        if (!record.hd) record.hd = source.hd;
        if (record.tyc.empty()) record.tyc = source.tyc;
        if (source.hip) add_alias(record, "HIP", std::to_string(source.hip));
        if (source.hd) add_alias(record, "HD", std::to_string(source.hd));
        add_alias(record, "TYC", source.tyc);
        record.aliases.insert(source.aliases.begin(), source.aliases.end());
    }

    size_t pastel_matches = 0;
    for (auto& record : all_stars)
    {
        if (record.duplicate_gaia) continue;
        if (pastel_count && (!record.aliases.empty() || !record.bayer.empty()))
        {
            std::vector<std::string> aliases;
            if (!record.companion)
            {
                aliases.push_back(record.bayer);
                if (!record.gliese.empty()) aliases.push_back("GJ " + record.gliese);
            }
            for (const auto& alias : record.aliases)
            {
                if (alias.compare(0, 5, "name:") == 0) aliases.push_back(alias.substr(5));
                else if (!record.companion)
                {
                    if (alias.compare(0, 6, "alias:") == 0) aliases.push_back(alias.substr(6));
                    else if (alias.compare(0, 3, "HD:") == 0 || alias.compare(0, 3, "HR:") == 0 ||
                        alias.compare(0, 4, "HIP:") == 0 || alias.compare(0, 4, "TYC:") == 0)
                        aliases.push_back(alias);
                }
            }
            record.pastel_temperature = reader.find_pastel_temperature(aliases);
            pastel_matches += record.pastel_temperature.has_value();
        }
        const auto& measured = record.pastel_temperature;
        const char fallback = std::isfinite(record.bv)
            ? get_color_code_from_temp(Star::temperature_from_BV(record.bv)) : record.color;
        record.color = record.separate_substellar ? 'p' : alienorum::CatalogReader::stellar_catalog_color(record.spectral_class,
            measured ? measured->lower : 0, measured ? measured->upper : 0, fallback);
    }
    std::cout << "Matched PASTEL temperatures to " << pastel_matches << " records.\n";

    for (const auto& [id, source] : bright_gaia)
    {
        const auto parent = gaia_records.find(source.primary);
        if (!source.component || source.primary == id || parent == gaia_records.end()) continue;
        auto& record = all_stars[gaia_records.at(id)];
        record.gaia_host_idx = parent->second;
        record.companion = true;
    }
    for (int index = 0; index < static_cast<int>(all_stars.size()); ++index)
    {
        auto& record = all_stars[index];
        if (!record.companion || record.duplicate_gaia) continue;
        record.host_idx = record.gaia_host_idx;
        if (record.host_idx >= 0 || !record.is_soles) continue;
        const auto parent = orig_host_to_star_idx.find(record.parent_row);
        if (parent != orig_host_to_star_idx.end() && parent->second != index)
        {
            record.host_idx = parent->second;
            continue;
        }
    }

    for (auto& record : all_stars)
    {
        if (record.host_idx < 0) continue;
        int primary = record.host_idx;
        std::unordered_set<int> ancestors;
        while (primary >= 0 && all_stars[primary].companion)
        {
            if (!ancestors.insert(primary).second)
            {
                primary = -1;
                break;
            }
            primary = all_stars[primary].host_idx;
        }
        record.primary_idx = primary;
        if (primary >= 0 && bright_gaia.count(record.gaia_id))
            all_stars[primary].supporting_primary = true;
    }

    // External Gaia and Tycho sources have no row in the app catalog.
    for (auto& record : all_stars)
    {
        if (record.duplicate_gaia) continue;
        if (record.ranking_magnitude() >= 10 && !record.supporting_primary &&
            !bright_gaia.count(record.gaia_id)) continue;
        record.include = true;
    }

    // 9. Create catalogs/cross_ref directory and write 88 constellation files
    mkdir("catalogs/cross_ref", 0775);

    std::map<std::string, std::vector<const StarRecord*>> cons_records;
    std::unordered_set<uint64_t> written_gaia;
    for (const auto& r : all_stars)
    {
        if (r.include && !r.cons.empty())
        {
            cons_records[r.cons].push_back(&r);
            if (r.gaia_id && !written_gaia.insert(r.gaia_id).second && bright_gaia.count(r.gaia_id))
            {
                std::cerr << "Duplicate bright Gaia source in cross-reference: " << r.gaia_id << '\n';
                return 1;
            }
        }
    }
    for (const auto& [id, source] : bright_gaia)
    {
        if (written_gaia.count(id)) continue;
        std::cerr << "Bright Gaia source has no cross-reference record: " << id << '\n';
        return 1;
    }

    constexpr std::array<std::string_view, 13> labels =
    {
        "#Catalog_row", "Gaia_Source_ID", "TYC", "HIP", "HD", "Gliese", "Bayer_Flamsteed",
        "Gould", "G_Cons", "Vmag", "C", "Gaia_Gmag", "G_source"
    };
    std::array<size_t, labels.size()> widths = {15, 20, 14, 10, 10, 16, 20, 6, 6, 7, 1, 9, 8};
    for (const auto& [cons, records] : cons_records)
    {
        for (const auto* record : records)
        {
            widths[0] = std::max(widths[0], record->catalog_row.size());
            widths[2] = std::max(widths[2], record->tyc.size());
            widths[5] = std::max(widths[5], record->gliese.size());
            widths[6] = std::max(widths[6], record->bayer_flam.size());
            widths[7] = std::max(widths[7], record->gould.size());
            widths[8] = std::max(widths[8], record->gould_cons.size());
        }
    }

    for (auto& [cons, recs] : cons_records)
    {
        std::stable_sort(recs.begin(), recs.end(), [](const StarRecord* a, const StarRecord* b)
        {
            return std::tie(a->soles_index, a->gaia_id) < std::tie(b->soles_index, b->gaia_id);
        });

        std::string filename = "catalogs/cross_ref/" + cons + ".dat";
        std::ofstream out(filename);
        if (!out.is_open())
        {
            std::cerr << "Could not write cross-reference: " << filename << '\n';
            return 1;
        }

        for (size_t column = 0; column < labels.size(); ++column)
            write_cross_ref_cell(out, labels[column], widths[column], false);
        out << "Aliases\n";
        for (const auto* record : recs)
        {
            const auto& r = *record;
            std::string gaia_s = (r.gaia_id > 0) ? std::to_string(r.gaia_id) : "";
            std::string hip_s = (r.hip > 0) ? std::to_string(r.hip) : "";
            std::string hd_s = (r.hd > 0) ? std::to_string(r.hd) : "";
            const double estimate = r.estimated_g();
            const bool measured = std::isfinite(r.gaia_g);
            char visual[24] = "";
            char gaia_g[24] = "";
            if (std::isfinite(r.vmag) && r.vmag < 99)
                snprintf(visual, sizeof(visual), "%+.2f", r.vmag);
            if (measured || std::isfinite(estimate))
                snprintf(gaia_g, sizeof(gaia_g), "%+.4f", measured ? r.gaia_g : estimate);
            const std::array<std::string_view, labels.size()> cells =
            {
                r.catalog_row, gaia_s, r.tyc, hip_s, hd_s, r.gliese, r.bayer_flam, r.gould, r.gould_cons,
                visual, std::string_view(&r.color, 1), gaia_g,
                measured ? "Gaia" : (std::isfinite(estimate) ? "estimate" : "V")
            };
            for (size_t column = 0; column < cells.size(); ++column)
                write_cross_ref_cell(out, cells[column], widths[column], column == 9 || column == 11);
            for (auto alias : r.aliases)
            {
                std::replace(alias.begin(), alias.end(), '\t', ' ');
                out << std::quoted(alias) << ' ';
            }
            out << '\n';
        }
        out.close();
        if (!out)
        {
            std::cerr << "Could not finish cross-reference: " << filename << '\n';
            return 1;
        }
    }
    std::cout << "Written cross-reference files for " << cons_records.size() << " constellations into catalogs/cross_ref/." << std::endl;

    // Export updated measurements separately. Preserve app row order and orbit links.
    std::ofstream soles_out("catalogs/cross_ref/stellar_measurements.txt");
    if (!soles_out) return 1;
    for (const auto& r : all_stars)
    {
        if (!r.is_soles || r.soles_index < 0) continue;
        std::string l = soles_lines[r.soles_index];
        if (r.pastel_temperature) bake_pastel_temperature(l, *r.pastel_temperature);
        if (r.gaia_id && &all_stars[gaia_records.at(r.gaia_id)] == &r &&
            l.size() >= 552 && l.compare(468, 3, "SC2") == 0)
        {
            std::string gaia = std::to_string(r.gaia_id);
            gaia.resize(20, ' ');
            l.replace(513, 20, gaia);
            if (std::isfinite(r.gaia_g))
            {
                std::ostringstream magnitude;
                magnitude << std::setprecision(14) << std::left << std::setw(18) << r.gaia_g;
                l.replace(534, 18, magnitude.str());
            }
        }

        soles_out << l << "\n";
    }
    soles_out.close();
    if (!soles_out) return 1;
    return 0;
}
