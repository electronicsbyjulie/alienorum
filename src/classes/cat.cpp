#include "browncatalog.h"
#include "catalog_id_fields.h"
#include "../catalog_lock_trace.h"
#include "numeric.h"
#include "exoplanetstatus.h"
#include "planetobservations.h"
#include "catalog_transfer.h"

#include <string>
#include <vector>
#include <iostream>
#include <algorithm>
#include <filesystem>
#include <sstream>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <chrono>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include <ctime>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <limits>
#include <string_view>
#include <charconv>
#include <set>
#include <string.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "cat.h"
#include "browncolor.h"
#include "serial.h"
#include "cons.h"
#include "shore.h"
#include "../globals.h"

namespace fs = std::filesystem;

static constexpr const char* nearby_stellar_systems = "catalogs/nearby_stellar_systems.json";

static json stellar_system_catalog()
{
    std::ifstream input("catalogs/stellar_systems.json");
    if (!input) return json::object();
    json records;
    input >> records;
    std::ifstream supplement(nearby_stellar_systems);
    if (supplement)
    {
        json nearby;
        supplement >> nearby;
        for (auto& system : nearby.at("systems")) records["systems"].push_back(std::move(system));
    }
    normalize_uncertain_numbers(records);
    return records;
}

static bool has_explicit_system(const json& catalog, uint32_t hd)
{
    if (!hd || !catalog.contains("systems")) return false;
    for (const auto& system : catalog.at("systems"))
        if (system.value("hd", 0u) == hd) return true;
    return false;
}

static bool is_visual_group(const json& catalog, const std::string& identifier)
{
    if (!catalog.contains("visual_groups")) return false;
    for (const auto& group : catalog.at("visual_groups"))
        if (group == identifier) return true;
    return false;
}

static bool replace_exoplanet_cache(const fs::path& temporary, const fs::path& destination)
{
#ifdef _WIN32
    return MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code error;
    fs::rename(temporary, destination, error);
    return !error;
#endif
}

// True for the GCVS eclipsing-binary codes E, EA, EB, EW and their subtypes, in any position of a
// compound type. ELL is ellipsoidal and EP a planetary transit, so neither answers true.
static bool is_eclipsing_type(const char *gcvs_vartype)
{
    std::string t = trim(gcvs_vartype);
    for (size_t start = 0; start <= t.size(); )
    {
        size_t end = t.find_first_of("/+", start);
        std::string tok = t.substr(start, (end == std::string::npos) ? std::string::npos : end - start);
        size_t flag = tok.find_first_of(":?");
        if (flag != std::string::npos) tok.resize(flag);
        if (tok == "E" || tok == "EA" || tok == "EB" || tok == "EW") return true;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

// Important: Catalogs not listed in this array will not be seen by the app and will not be loaded!
// Its function is to prevent miscellaneous files and folders in the catalogs/ dir from being mistaken for real catalogs.
std::vector<std::string> known_catalog_names =
{
    "Gliese", "GJ", "Gliese-Jahreiss",
    "HD", "HenryDraper",
    "Hipparcos",
    "Uranometria",
    "USNO", "SAO",
    "BSC", "BrightStarCatalog", "BrightStarCatalogue",
    "WD",
#if _USE_CCDM
    "CCDM",
#endif
    "SB9",
    "GCVS",
    "PASTEL",
    "StellarRotation",
    "2MASS",
    "REGALADE",
    "GALEX",
    "UNGC",
    "RC3",
    "astorb",
    "comets"
    // TODO: Add hundreds more...
};

std::vector<std::string> CatalogReader::find_catalogs(std::string path)
{
    std::vector<std::string> results;
    try
    {
        for (const auto& entry : fs::directory_iterator(path))
        {
            std::string entry_name = entry.path().filename().string();
            if (fs::is_directory(entry.path())
                &&
                std::find(known_catalog_names.begin(), known_catalog_names.end(), entry_name) != known_catalog_names.end()
               )
            {
                results.push_back(path + _FSSTR + entry_name);
            }
        }
    }
    catch (const fs::filesystem_error& e)
    {
        std::cerr << "Error: " << e.what() << '\n';
    }

    return results;
}

void CatalogReader::download_catalogs(bool hih)
{
    bool separator_yet = false;
    const std::string path = "catalogs" _FILESLASH "urls.dat";
    const std::unique_ptr<FILE, decltype(&fclose)> fp(fopen(path.c_str(), "rb"), fclose);
    if (!fp)
    {
        std::cerr << "File not found " << path << std::endl;
        throw 0xbadf12e;
    }

    char buffer[1024], *catname = nullptr, *url = nullptr;
    std::string destfname = "";
    int i, j, l;
    while (!abort_load && fgets(buffer, 1020, fp.get()))
    {
        if (buffer[0] == '#')
        {
            if (buffer[1] == '#' && buffer[2] == '#' && buffer[3] == '#') separator_yet = true;
            continue;
        }

        for (i=0; buffer[i] && buffer[i] <= ' '; i++);
        catname = &buffer[i];
        if (!*catname) continue;
        if (catname[0] == '#') continue;

        if (hih && !separator_yet) continue;

        for (j=i; buffer[j] && buffer[j] > ' '; j++);
        buffer[j] = 0;

        std::string destdir = (std::string)"catalogs" + _FSSTR + (std::string)catname;

        for (j++; buffer[j] && buffer[j] <= ' '; j++);

        for (l=j; buffer[l] && buffer[l] > ' '; l++);
        buffer[l] = 0;
        destfname = destdir + _FSSTR + std::string(&buffer[j]);
        if (!destfname.size()) continue;

        for (l++; buffer[l] && buffer[l] <= ' '; l++);
        url = &buffer[l];
        if (!*url) continue;

        for (; buffer[l] && buffer[l] > ' '; l++);
        buffer[l] = 0;

        fs::path dest_unzipped(destfname);
        if (dest_unzipped.extension() == ".gz") dest_unzipped.replace_extension();
        if (dest_unzipped.filename() == "HGCA_vEDR3.fits" &&
            (fs::exists("catalogs/GAIA/catalog.dat") || fs::exists("catalogs/GAIA/catalog.dat.gz") ||
             fs::exists("catalogs/GAIA/hgca_edr3.dat") || fs::exists("catalogs/GAIA/hgca_edr3.dat.gz"))) continue;
        if (!fs::exists(destfname) && !fs::exists(dest_unzipped))
        {
            if (radio_silence) continue;
            std::error_code error;
            fs::create_directories(destdir, error);
            if (error)
            {
                std::cerr << "Could not create " << destdir << " (" << error.message() << ")." << std::endl;
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(mtx);
                loading_msg = std::string("Downloading ") + catname + " catalog...";
            }

            std::cout << "Download " << catname << " as " << destfname << " from " << url << " and unzip to " << dest_unzipped << std::endl;
            if (!download_file(url, destfname)) continue;
        }

        // Any .gz files in the destination folder, unzip them.
        for (const auto& entry : fs::directory_iterator(destdir))
        {
            std::string entry_name = entry.path().filename().string();
            // std::cout << entry_name << std::endl;

            i = entry_name.size();
            j = i - 3;
            if (j>4 && !strcmp(".tar.gz", &entry_name.c_str()[j-4]))
            {
                std::string entry_path = destdir + _FSSTR + entry_name;
                extract_archive(entry_path.c_str());
            }
            else if (j >= 0 && !strcmp(".gz", &entry_name.c_str()[j]))
            {
                std::string decompressed_name = entry_name.substr(0, entry_name.size()-3);
                std::string entry_path = destdir + _FSSTR + entry_name;
                std::string decompressed_path = destdir + _FSSTR + decompressed_name;
                if (!fs::exists((decompressed_path).c_str()))
                {
                    extract_archive(entry_path.c_str());
                }
            }
        }
    }
}

// Catalog Julian epochs use noon and a 365.25-day Julian year.
static constexpr double catalog_j2000 = 2451545.0;

static double catalog_julian_epoch(double year)
{
    return catalog_j2000 + (year - 2000.0) * 365.25;
}

static double local_catalog_epoch(const json& record)
{
    const auto date = record.find("EpochJD");
    if (date != record.end() && date->is_number()) return date->get<double>();
    return catalog_julian_epoch(record.at("Epoch").get<double>());
}

// Assumes no other star catalogs have been loaded before Gliese,
// since Gliese contains the Sun.
static void set_icrs_astrometry(Star& star, double ra, double dec, double source_year,
    double projected_ra_per_year, double declination_per_year)
{
    const double elapsed = 2000 - source_year;
    const double longitude_per_year = projected_ra_per_year / std::max(1e-12, cos(dec));
    star.right_ascension = std::remainder(ra + elapsed * longitude_per_year, 2 * _pi);
    star.declination = dec + elapsed * declination_per_year;
    if (star.declination > half_pi || star.declination < -half_pi)
    {
        star.declination = copysign(_pi, star.declination) - star.declination;
        star.right_ascension = std::remainder(star.right_ascension + _pi, 2 * _pi);
        declination_per_year = -declination_per_year;
    }
    if (star.right_ascension < 0) star.right_ascension += 2 * _pi;
    star.epoch = catalog_j2000;
    star.proper_motion_RA = longitude_per_year / oneyear;
    star.proper_motion_decl = declination_per_year / oneyear;
}

static bool catalog_icrs_position(const char* row, double& ra, double& dec)
{
    char field[16];
    CatalogReader::read_field_onebased(row, 52, 63, field);
    if (!parse_numeric_value(field, ra)) return false;
    CatalogReader::read_field_onebased(row, 65, 76, field);
    if (!parse_numeric_value(field, dec)) return false;
    if (ra < 0 || ra > 360 || std::abs(dec) > 90) return false;
    ra *= fiftyseventh;
    dec *= fiftyseventh;
    return true;
}

int CatalogReader::read_Gliese_catalog(CelestialObject **cels, int max)
{
    std::string path = "catalogs" _FILESLASH "Gliese" _FILESLASH "catalog.dat";
    char buffer[300];
    char field[32];
    int num_read = 0;
    int offset, j;
    double deg, mnt, sec, ep_y, pm, pmtheta, absmagn;
    std::string build_name;
    Star *s, *A = nullptr;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    if (!hdcache)
    {
        hdcache = new Star*[MAX_HD+1];
        memset(hdcache, 0, sizeof(Star*)*(MAX_HD+1));
    }
    if (!hipcache)
    {
        hipcache = new Star*[MAX_HIP+1];
        memset(hipcache, 0, sizeof(Star*)*(MAX_HIP+1));
    }

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 300, fp))
    {
        s = new Star();
        s->type = star;

        //    1-  8  A8     ---     Name    *Identifier ; see remarks.
        // Note on Name: the following acronyms are used:
        //      Gl   Gliese: CNS2,                                 =1969VeARI..22....1G
        //      GJ   Gliese & Jahreiss, A&AS, 38, 423 (1979)
        //      Wo   Woolley et al.,   Roy. Obs. Ann. No. 5 (1970)
        //      NN   newly added stars (number added at CDS)
        read_field_onebased(buffer, 1, 8, field);
        if (field[0] == 'G' && field[1] == 'l')
            build_name = "GJ ";
        else if (field[0] == 'G' && field[1] == 'J')
            build_name = "GJ ";
        else if (field[0] == 'W' && field[1] == 'o')
            build_name = "GJ ";
        else if (field[0] == 'N' && field[1] == 'N')
            build_name = "GJ ";
        else build_name = trim(field);

        float f = atof(&field[2]);
        j = floor(f);
        if (j)
        {
            build_name += std::to_string(j);
            if (field[6] == '.')
                build_name += std::string(&field[6]);
        }

        //   9- 10  A2     ---     Comp     Components (A,B,C,... )
        read_field_onebased(buffer, 9, 10, field);
        if (field[0] == '1') field[0] = ' ';                // SMH!!!
        std::string comp = trim(field);
        if (comp.size())
        {
            if (comp.c_str()[0] <= 'A')
            {
                A = nullptr;
            }

            build_name += (std::string)" " + comp;
            if (field[0] == '-') field[0] = 'D';            // GJ 1255 fix
            if (field[0] == 'A') A = s;
            s->set_component(field[0], A);

        }

        strcpy(s->Gliese, trim(build_name).c_str());
        strcpy(s->name, s->Gliese);

        double ra, dec, ra2000, dec2000;

        //  13- 14  I2     h       RAh      ? Right Ascension B1950 (hours)
        read_field_onebased(buffer, 13, 14, field);
        deg = atof(field) * 15;

        //  16- 17  I2     min     RAm      ? Right Ascension B1950 (minutes)
        read_field_onebased(buffer, 16, 17, field);
        mnt = atof(field) * 15;

        //  19- 20  I2     s       RAs      ? Right Ascension B1950 (seconds)
        read_field_onebased(buffer, 19, 20, field);
        sec = atof(field) * 15;

        ra = (deg + mnt/60 + sec/3600) * fiftyseventh;

        //      22  A1     ---     DE-      Declination B1950 (sign)
        read_field_onebased(buffer, 22, 22, field);
        int sgndecl = (field[0] == '-') ? -1 : 1;

        //  23- 24  I2     deg     DEd      ? Declination B1950 (degrees)
        read_field_onebased(buffer, 23, 24, field);
        deg = atof(field);

        //  26- 29  F4.1   arcmin  DEm      ? Declination B1950 (minutes)
        read_field_onebased(buffer, 26, 29, field);
        mnt = atof(field);
        sec = 0;

        dec = (deg + mnt/60 + sec/3600) * fiftyseventh * sgndecl;
        if (ra || dec)
        {
            convert_to_J2000(ra, dec, 1950, ra2000, dec2000, true);
            s->right_ascension = ra2000;
            s->declination = dec2000;
            s->epoch = catalog_j2000;
        }
        else
        {
            s->mass = solar_mass;
            s->epoch = catalog_j2000;
        }

        //  31- 36  F6.3 arcsec/yr pm       ? Total proper motion
        read_field_onebased(buffer, 31, 36, field);
        pm = atof(field) / 3600 * fiftyseventh / oneyear;

        //  38- 42  F5.1   deg     pmPA     ? Direction angle of proper motion
        read_field_onebased(buffer, 38, 42, field);
        pmtheta = atof(field) * fiftyseventh;

        s->proper_motion_RA = pm * sin(pmtheta) / std::max(1e-12, cos(s->declination));
        s->proper_motion_decl = pm * cos(pmtheta);

        //  44- 49  F6.1   km/s    RV       ? Radial velocity
        read_field_onebased(buffer, 44, 49, field);
        s->radial_velocity = atof(field) * 1000;

        //  55- 66  A12    ---     Sp       Spectral type or color class
        read_field_onebased(buffer, 55, 66, field);
        strcpy(s->spectral_type, trim(field).c_str());

        //  68- 73  F6.2   mag     Vmag     Apparent magnitude
        read_field_onebased(buffer, 68, 73, field);
        s->apparent_magnitude = atof(field);

        //  76- 80  F5.2   mag     B-V      ? color
        read_field_onebased(buffer, 76, 80, field);
        if (parse_numeric_value(field, s->BV_color)) s->is_bv_observed = true;

        //  83- 87  F5.2   mag     U-B      ? color
        read_field_onebased(buffer, 83, 87, field);
        s->UB_color = atof(field);

        //  90- 94  F5.2   mag     R-I      ? color
        read_field_onebased(buffer, 90, 94, field);
        s->RI_color = atof(field);

        // 109-114  F6.1   mas     plx      ? Resulting parallax
        read_field_onebased(buffer, 109, 114, field);
        s->parallax = atof(field) / 1000 / 3600 * fiftyseventh;

        // 122-126  F5.2   mag     Mv       Absolute visual magnitude
        read_field_onebased(buffer, 122, 126, field);
        if (trim(field).size())
        {
            absmagn = atof(field);
            if (absmagn) s->absolute_magnitude = absmagn;
            s->distance = CelestialObject::distance_from_magnitudes(s->apparent_magnitude, absmagn);
            s->distance_known = true;
        }

        // Sun is distance zero.
        if (!s->right_ascension && !s->declination)
        {
            if (!num_read)
            {
                s->distance = 0;
                s->distance_known = true;
                s->mass = solar_mass;
                s->volumetric_mean_radius = solar_radius;
                assert(!isinf(s->volumetric_mean_radius));
            }
            else
            {
                if (s->multisys)
                {
                    s->multisys->unlink();
                    delete s->multisys;
                }
                delete s;
                continue;
            }
        }

        // 147-152  I6     ---     HD       [15/352860]? designation
        read_field_onebased(buffer, 147, 152, field);
        s->HD = atoi(field);
        if (!hdcache[s->HD]) hdcache[s->HD] = s;

        // 154-166  A13    ---     DM       Durchmusterung Identification (BD/CD/CP survey+zone+sequential)
        // Many Gliese/Woolley entries (e.g. old "Wo" numbers, like GJ 9827) carry no HD or HIP at
        // all, so this is often the only identifier this catalog shares with Hipparcos/BSC -- it's
        // what lets those later readers recognize the star instead of creating a duplicate.
        read_field_onebased(buffer, 154, 155, field);
        if ((field[0] == 'B' || field[0] == 'C') && field[1] != ' ')
        {
            s->Bonn_survey[0] = field[0];
            s->Bonn_survey[1] = field[1];
            read_field_onebased(buffer, 156, 158, field);
            s->Bonn_survey_sign = field[0];
            s->Bonn_survey_declination = atoi(field);
            read_field_onebased(buffer, 159, 166, field);
            s->Bonn_survey_sequential = atoi(field);

            std::string dmkey = bonn_survey_key(s->Bonn_survey, s->Bonn_survey_declination, s->Bonn_survey_sequential, s->Bonn_survey_sign);
            if (dmkey.size() && !dmcache.count(dmkey)) dmcache[dmkey] = s;
        }

        s->update_location(J2000_TIME_T);

        if (!num_read)
        {
            Point reference_pole = ecliptic_north;
            std::ifstream metadata("catalogs/planets.json");
            if (metadata)
            {
                json records;
                metadata >> records;
                normalize_uncertain_numbers(records);
                for (const auto& record : records)
                {
                    if (record.value("BODYNAME", "") != s->name) continue;
                    if (record.contains("NorthPoleRA") && record.contains("NorthPoleDecl"))
                    {
                        reference_pole = Point::from_ra_dec(record.at("NorthPoleRA").get<double>() * fiftyseventh,
                            record.at("NorthPoleDecl").get<double>() * fiftyseventh, light_year);
                    }
                }
            }
            Rotation rot = align_points_3d(reference_pole, ecliptic_north, center);
            s->obliquity = rot.a;
            s->equinox = find_angle_along_vector(rot.v, zaxis, center, yaxis);
            if (s->equinox < 0) s->equinox += (_pi*2);

            s->location.local_system_plane = s->location.equatorial_plane = rot;
            s->known_poles = true;
        }
        else
        {
            s->update_location(J2000_TIME_T);
            // Assumed 90 degree inclination for all extrasolar systems unless inclination known.
            s->location.equatorial_plane = s->location.local_system_plane =
                align_points_3d(cels[0]->location.system_center, Point(0,0,light_year*1e9), s->location.system_center);
        }

        if (num_read)
        {
            s->estimate_radius();
            s->estimate_mass();
        }

        append_cel(s);

        num_read++;
        if ((offset+num_read) >= (max-1)) break;

        mtx.lock();
        if (!(num_read % 123)) loading_msg = std::string("Loaded ") + std::to_string(num_read) + std::string(" objects from Gliese's Third Catalogue of Nearby Stars...");
        mtx.unlock();
    }

    fclose(fp);

    ncelobjs = num_read;
    path = "catalogs" _FILESLASH "CNS5" _FILESLASH "cns5.dat";
    fp = fopen(path.c_str(), "rb");
    if (!fp)
    {
        std::cerr << "ERROR: Missing CNS5 catalog." << std::endl;
        return num_read;
    }
    while (fgets(buffer, 300, fp))
    {
        //   6- 11  A6    ---       GJ      Gliese-Jahreiss number (gj_id)
        read_field_onebased(buffer, 6, 11, field);
        float f = atof(field);
        if (f > 9848.05) continue;              // 9848 is the highest number in the CNS3
        std::string Gliese = trim(field);
        if (Gliese.empty() || !std::isdigit(static_cast<unsigned char>(Gliese[0]))) continue;
        Gliese = std::string("GJ ") + Gliese;

        Star *s = nullptr;
        for (j=0; !s && j<ncelobjs; j++) if (!strcmp(Gliese.c_str(), ((Star*)cels[j])->Gliese)) s = (Star*)cels[j];

        // CNS5 drops spectral type and B-V, so its new stars are unusable here: it serves only
        // to update a few fields (radial velocity) on stars CNS3 already supplied.
        if (!s) continue;

        //  48- 53  I6    ---       HIP     ?=- Hipparcos identifier (hip_id)
        read_field_onebased(buffer, 48, 53, field);
        s->HIP = atoi(field);
        if (!hipcache[s->HIP]) hipcache[s->HIP] = s;

        double source_ra, source_dec;
        read_field_onebased(buffer, 55, 74, field);
        const bool has_ra = parse_numeric_value(field, source_ra);
        read_field_onebased(buffer, 76, 98, field);
        const bool has_dec = parse_numeric_value(field, source_dec);
        read_field_onebased(buffer, 100, 108, field);
        const bool has_epoch = parse_numeric_value(field, ep_y);

        read_field_onebased(buffer, 130, 148, field);
        double parallax_mas;
        if (parse_numeric_value(field, parallax_mas) && parallax_mas > 0)
        {
            s->distance = 1000 * parsec / parallax_mas;
            s->parallax = parallax_mas * fiftyseventh / 3600000;
            s->distance_known = true;
            s->absolute_magnitude = s->apparent_magnitude - 5 * log10(fmax(AU, s->distance) / (10 * parsec));
        }

        constexpr double mas_to_radians = fiftyseventh / 3600000;
        const double latitude = has_dec ? source_dec * fiftyseventh : s->declination;
        double pmra, pmdec;
        read_field_onebased(buffer, 184, 206, field);
        const bool has_pmra = parse_numeric_value(field, pmra);
        read_field_onebased(buffer, 230, 252, field);
        const bool has_pmdec = parse_numeric_value(field, pmdec);
        if (has_ra && has_dec && has_epoch)
        {
            set_icrs_astrometry(*s, source_ra * fiftyseventh, latitude, ep_y,
                has_pmra ? pmra * mas_to_radians : s->proper_motion_RA * oneyear * cos(latitude),
                has_pmdec ? pmdec * mas_to_radians : s->proper_motion_decl * oneyear);
        }
        else
        {
            if (has_pmra) s->proper_motion_RA = pmra * mas_to_radians / (oneyear * std::max(1e-12, cos(s->declination)));
            if (has_pmdec) s->proper_motion_decl = pmdec * mas_to_radians / oneyear;
        }

        // 297-319 F23.18 km/s      RV      ?=- Spectroscopic radial velocity (rv)
        read_field_onebased(buffer, 297, 319, field);
        s->radial_velocity = atof(field) * 1000;
    }

    return num_read;
}

int CatalogReader::read_BrightStars_catalog(CelestialObject **cels, int max)
{
    const json systems = stellar_system_catalog();
    std::string path = "catalogs" _FILESLASH "BSC" _FILESLASH "catalog";
    char buffer[65536];
    char field[32];
    int num_read = 0;
    int offset, j;
    uint32_t HD, HR;
    double deg, mnt, sec;
    bool HDfound;
    double f;
    // StarMulti *current_multi = nullptr;
    double current_multi_ra = -1e9, current_multi_decl = -1e9;
#define ra_dec_multi_limit (fiftyseventh / 60)

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);

    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    if (!hdcache)
    {
        hdcache = new Star*[MAX_HD+1];
        memset(hdcache, 0, sizeof(Star*)*(MAX_HD+1));
    }
    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    Star *s, *A = nullptr;
    while (fgets(buffer, 65520, fp))
    {
        bool is_new = false;

        //   1-  4  I4     ---     HR       [1/9110]+ Harvard Revised Number = Bright Star Number
        read_field_onebased(buffer, 1, 4, field);
        HR = atoi(field);

        read_field_onebased(buffer, 26, 31, field);
        HD = atoi(field);

        //  15- 25  A11    ---     DM       Durchmusterung Identification (zone in bytes 17-19)
        // Parsed ahead of the existence check (rather than where the rest of the fields are read,
        // further below) so it can double as a cross-catalog match key: some BSC stars carry a DM
        // but no HD, and may already exist under that DM from a prior Gliese load.
        char dm_survey[3] = {0,0,0};
        char dm_sign = 0;
        int dm_decl = 0;
        unsigned int dm_seq = 0;
        read_field_onebased(buffer, 15, 16, field);
        dm_survey[0] = field[0];
        dm_survey[1] = field[1];
        read_field_onebased(buffer, 17, 19, field);
        dm_sign = field[0];
        dm_decl = atoi(field);
        read_field_onebased(buffer, 20, 25, field);
        dm_seq = atoi(field);
        std::string dmkey = bonn_survey_key(dm_survey, dm_decl, dm_seq, dm_sign);

        HDfound = false;
        if (HD)
        {
            if (hdcache[HD])
            {
                s = hdcache[HD];
                HDfound = true;
            }
            for (j=0; j<offset; j++)
            {
                if (cels[j]->type == star && ((Star*)cels[j])->HD == HD)
                {
                    HDfound = true;
                    s = (Star*)cels[j];
                    break;
                }
            }
        }

        // A shared Durchmusterung entry does not always mean the same star. Only trust the DM match when it doesn't contradict an HD# already known to be distinct.
        if (!HDfound && dmkey.size() && dmcache.count(dmkey))
        {
            Star *dmcand = dmcache[dmkey];
            if (!dmcand->HD || !HD || dmcand->HD == HD)
            {
                s = dmcand;
                HDfound = true;
            }
        }

        if (!HDfound)
        {
            s = new Star();
            s->type = star;
            is_new = true;
        }

        read_field_onebased(buffer, 1, 4, field);
        s->HR = HR;

        //   5- 14  A10    ---     Name     Name, generally Bayer and/or Flamsteed name
        read_field_onebased(buffer, 5, 14, field);
        if (strlen(trim(field).c_str())) strcpy(s->name, trim(field).c_str());
        s->namelen = strlen(s->name);

        s->Bonn_survey[0] = dm_survey[0];
        s->Bonn_survey[1] = dm_survey[1];
        s->Bonn_survey_sign = dm_sign;
        s->Bonn_survey_declination = dm_decl;
        s->Bonn_survey_sequential = dm_seq;
        if (dmkey.size() && !dmcache.count(dmkey)) dmcache[dmkey] = s;

        read_field_onebased(buffer, 5, 7, field);
        s->FlamsteedNo = atoi(field);
        read_field_onebased(buffer, 8, 11, field);
        std::string bayer = trim(field);
        if (!bayer.empty() && field[3] < 'A')
        {
            s->BayerGrkno = grkno_from_abbrev(field);
        }
        read_field_onebased(buffer, 12, 14, field);
        std::string cons = trim(field);

        if (cons.size())
        {
            if (bayer.size())
            {
                strcpy(s->Bayer, (bayer
                                  + std::string(bayer.size() < 3 ? " " : "")
                                  + std::string(bayer.size() < 4 ? " " : "")
                                  + cons).c_str());

                strcpy(s->constellation, cons.c_str());
            }

            if (s->FlamsteedNo)
            {
                strcpy(s->Flamsteed, (std::to_string(s->FlamsteedNo)
                                      + std::string((s->FlamsteedNo < 10) ? " " : "")
                                      + std::string((s->FlamsteedNo < 100) ? " " : "")
                                      + std::string((s->FlamsteedNo < 1000) ? " " : "")
                                      + cons).c_str());

                strcpy(s->constellation, cons.c_str());
            }
        }

        //   26- 31  I6     ---     HD       [1/225300]? Henry Draper Catalog Number
        read_field_onebased(buffer, 26, 31, field);
        if (strlen(trim(field).c_str())) s->HD = atoi(field);

        //   32- 37  I6     ---     SAO      [1/258997]? SAO Catalog Number
        read_field_onebased(buffer, 32, 37, field);
        s->SAO = atoi(field);

        s->gotta_be_named_something();

        //   76- 77  I2     h       RAh      ?Hours RA, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 76, 77, field);
        deg = atof(field) * 15;

        //   78- 79  I2     min     RAm      ?Minutes RA, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 78, 79, field);
        mnt = atof(field) * 15;

        //   80- 83  F4.1   s       RAs      ?Seconds RA, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 80, 83, field);
        sec = atof(field) * 15;

        s->right_ascension = (deg + mnt/60 + sec/3600) * fiftyseventh;

        //       84  A1     ---     DE-      ?Sign Dec, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 84, 84, field);
        int sgndecl = (field[0] == '-') ? -1 : 1;

        //   85- 86  I2     deg     DEd      ?Degrees Dec, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 85, 86, field);
        deg = atof(field);

        //   87- 88  I2     arcmin  DEm      ?Minutes Dec, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 87, 88, field);
        mnt = atof(field);

        //   89- 90  I2     arcsec  DEs      ?Seconds Dec, equinox J2000, epoch 2000.0 (1)
        read_field_onebased(buffer, 89, 90, field);
        sec = atof(field);

        s->declination = (deg + mnt/60 + sec/3600) * fiftyseventh * sgndecl;
        if (!s->right_ascension && !s->declination)
        {
            if (is_new) delete s;
            continue;
        }
        s->epoch = catalog_j2000;

        if (!s->get_component() && buffer[49] > ' ' && !has_explicit_system(systems, HD))
        {
            if (fabs(current_multi_ra - s->right_ascension) > ra_dec_multi_limit
                    && fabs(current_multi_decl - s->declination) > ra_dec_multi_limit
               )
            {
                // current_multi = nullptr;
                current_multi_ra = s->right_ascension;
                current_multi_decl = s->declination;
                A = nullptr;
            }
            s->set_component(buffer[49], A);
            // current_multi = s->multisys;
            if (buffer[49] == 'A') A = s;
        }

        //  103-107  F5.2   mag     Vmag     ?Visual magnitude (1)
        read_field_onebased(buffer, 103, 107, field);
        s->apparent_magnitude = atof(field);

        //  110-114  F5.2   mag     B-V      ? B-V color in the UBV system
        read_field_onebased(buffer, 110, 114, field);
        if (parse_numeric_value(field, s->BV_color)) s->is_bv_observed = true;

        //  116-120  F5.2   mag     U-B      ? U-B color in the UBV system
        read_field_onebased(buffer, 116, 120, field);
        s->UB_color = atof(field);

        //  122-126  F5.2   mag     R-I      ? R-I   in system specified by n_R-I
        read_field_onebased(buffer, 122, 126, field);
        s->RI_color = atof(field);

        //  128-147  A20    ---     SpType   Spectral type
        read_field_onebased(buffer, 128, 147, field);
        strcpy(s->spectral_type, trim(field).c_str());

        //  149-154  F6.3 arcsec/yr pmRA    *?Annual proper motion in RA J2000, FK5 system
        read_field_onebased(buffer, 149, 154, field);
        s->proper_motion_RA = atof(field) * fiftyseventh / 3600 / oneyear;

        //  155-160  F6.3 arcsec/yr pmDE     ?Annual proper motion in Dec J2000, FK5 system
        read_field_onebased(buffer, 155, 160, field);
        s->proper_motion_decl = atof(field) * fiftyseventh / 3600 / oneyear;

        //  162-166  F5.3   arcsec  Parallax ? Trigonometric parallax (unless n_Parallax)
        read_field_onebased(buffer, 162, 166, field);
        f = atof(field);
        if (f > 0)
        {
            s->parallax = f;
            s->distance = parsec / s->parallax;
            s->distance_known = true;
            s->parallax /= fiftyseven * 3600;
        }
        else if (!s->distance_known) s->distance = light_year*1e4;

        //  167-170  I4     km/s    RadVel   ? Heliocentric Radial Velocity
        read_field_onebased(buffer, 167, 170, field);
        s->radial_velocity = atof(field) * 1000;

        // Estimate some more parameters based on the data.
        if (!strlen(s->name))
        {
            if (s->HD) strcpy(s->name, ((std::string)"HD" + std::to_string(s->HD)).c_str());
            s->namelen = strlen(s->name);
        }

        s->VR_color = (s->RI_color + s->BV_color*2) / 3;      // VERY rough estimate
        double intrinsic_brightness = pow(magnbase, -s->apparent_magnitude) * pow(fmax(AU, s->distance) / parsec / 10, 2);
        s->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;

        s->estimate_radius();
        s->estimate_mass();

        s->update_location(J2000_TIME_T);
        // Assumed 90 degree inclination for all extrasolar systems unless inclination known.
        if (!s->Gliese[0])
            s->location.equatorial_plane = s->location.local_system_plane =
                                               align_points_3d(cels[0]->location.system_center, Point(0,0,light_year*1e9), s->location.system_center);

        // Register every component's own HD, not just the 'A'/primary one: each ADS component here
        // carries its own distinct HD number (e.g. Gam1Vel/HD68243 vs Gam2Vel/HD68273, comp 'B'/'A'
        // respectively), so gating this on comp<='A' left 'B'/'C' components unfindable by HD --
        // Hipparcos would then create a second, Bayer-less duplicate for that HD, and Uranometria
        // would attach that component's Gould number to the duplicate instead of to the real star.
        if (HD) hdcache[HD] = s;

        if (is_new)
        {
            append_cel(s);
            num_read++;
            if ((offset+num_read) >= (max-1)) break;
        }

        mtx.lock();
        if (!(num_read % 123)) loading_msg = std::string("Loaded ") + std::to_string(num_read) + std::string(" objects from Bright Star Catalogue...");
        mtx.unlock();
    }
    fclose(fp);
    return num_read;
}

static void apply_orbital_mass(Star& star, double mass, const char* method, bool assume_dwarf = true)
{
    if (!(mass > 0) || !std::isfinite(mass) || star.mass > 0) return;
    star.mass = mass;
    star.stellar_parameters["mass_solar_estimated"] = true;
    star.stellar_parameters["mass_method"] = method;
    if (!assume_dwarf || star.is_white_dwarf()) return;
    if (!(star.volumetric_mean_radius > 0))
    {
        if (mass <= .075 * solar_mass) star.volumetric_mean_radius = jupiter_radius;
        else
        {
            const double index = Star::get_mseqidx_from_mass(mass / solar_mass);
            star.volumetric_mean_radius = Star::interpolate_mseq_rad(index) * solar_radius;
            if (!(star.temperature > 0)) star.temperature = Star::interpolate_mseq_temp(index);
        }
    }
    estimate_catalog_absolute_magnitude(star, false, true);
}

bool CatalogReader::load_Hipparcos_orbit_line(const char* buffer, CelestialObject** cels, int max, int& offset)
{
    char field[32];
    uint32_t HIP;
    Star *s = nullptr;

    //   1-  6  I6    ---      HIP      Identifier (HIP)                         (D01)
    read_field_onebased(buffer, 1, 6, field);
    HIP = atoi(field);

    // Reject only the superseded photocentre fits, before creating a component
    // or locking the system plane. Keep independent binary solutions (BY Dra AB).
    // Rho CrB: CHARA Paper 38 and Fulton et al. 2016. Gl 433: Delfosse et al.
    // 2013. BY Dra: Boden & Lane 2001.
    read_field_onebased(buffer, 8, 17, field);
    const double days = atof(field);
    if ((HIP == 78459 && days == 77.9996) || (HIP == 56528 && days == 500.2892) ||
        (HIP == 91009 && days == 114.0199)) return false;

    Star* A = nullptr;
    if (hipcache && HIP <= MAX_HIP)
    {
        A = hipcache[HIP];
        if (A && (A->seqno < 0 || A->seqno >= ncelobjs || cels[A->seqno] != A))
        {
            A = hipcache[HIP] = nullptr;
        }
    }
    if (!A)
    {
        for (int i = 0; cels[i]; i++)
        {
            if (cels[i]->typeclass() == class_star && ((Star*)cels[i])->HIP == HIP)
            {
                A = (Star*)cels[i];
                if (hipcache && HIP <= MAX_HIP)
                {
                    hipcache[HIP] = A;
                }
                break;
            }
        }
    }
    if (!A)
    {
        return false;
    }

    A->set_component('A', A);

    s = A->multisys->get_member('B');

    if (!s)
    {
        s = new Star();
        append_cel(s);
        offset++;
        s->absolute_magnitude = 1e29;
    }
    s->make_companion_of(A, 'B');
    s->epoch = A->epoch;

    //   8- 17  F10.4 d        P        Orbital period                           (DO2)
    s->orbit->period = days * oneday;

    //  19- 29  F11.4 d        T       *Time of periastron passage (JD-2440000)  (DO3)
    read_field_onebased(buffer, 19, 29, field);
    s->orbit->epoch = 2440000 + atof(field);

    //  31- 38  F8.2  mas      a0       Semi-major axis of photocentric orbit    (DO4)
    read_field_onebased(buffer, 31, 38, field);
    s->orbit->photocentric_semimajor_axis = (atof(field) / 206264806) * s->distance;

    //  40- 45  F6.4  ---      ecc      [0,1] Eccentricity                       (DO5)
    read_field_onebased(buffer, 40, 45, field);
    s->orbit->eccentricity = atof(field);

    //  47- 52  F6.2  deg      w       *[0,360] Argument of periastron           (DO6)
    read_field_onebased(buffer, 47, 52, field);
    s->orbit->arg_periapsis = atof(field) * fiftyseventh;

    //  54- 59  F6.2  deg      i       *[0,180] Inclination                      (DO7)
    read_field_onebased(buffer, 54, 59, field);
    const bool inclination_supplied = !trim(field).empty();
    double inclination = inclination_supplied ? atof(field) * fiftyseventh : _pi / 2;
    s->orbit->inclination = A->obliquity = 0;
    s->orbit->heliocentric_inclination = inclination;

    //  61- 66  F6.2  deg      Omega   *[0,360] Position angle of the node       (DO8)
    read_field_onebased(buffer, 61, 66, field);
    const bool node_supplied = !trim(field).empty();
    double node = atof(field) * fiftyseventh;
    s->orbit->ascending_node = A->obliquity = 0;
    s->orbit->heliocentric_node = node;

    A->known_poles = inclination_supplied && node_supplied;
    A->obliquity = 0;
    A->equinox = 0;
    if (!A->location.system_center.magnitude())
    {
        A->location.system_center = Point::from_ra_dec(A->right_ascension, A->declination, A->distance);
    }
    A->location.local_system_plane = system_plane_from_incl_and_node(inclination, node, A->location.system_center);
    A->location.orbital_plane = A->location.local_system_plane;
    A->location.equatorial_plane = A->location.local_system_plane;
    A->lock_system_plane = true;
    A->lock_equatorial_plane = true;

    s->location = A->location;
    s->location.local_system_plane = A->location.local_system_plane;
    s->location.orbital_plane = A->location.local_system_plane;
    s->location.equatorial_plane = A->location.equatorial_plane;
    s->lock_system_plane = true;
    s->lock_equatorial_plane = true;
    s->known_poles = A->known_poles;
    s->obliquity = 0;
    s->equinox = 0;

    s->distance_known = A->distance_known;
    const double p = s->orbit->period;
    const double axis = s->orbit->photocentric_semimajor_axis;
    if (!(s->mass > 0) && (s->spectral_type[0] || s->is_bv_observed)) s->estimate_mass();
    if (!(s->mass > 0) && A->mass > 0 && A->distance_known && axis > 0 && p > 0)
    {
        // With negligible secondary light the photocentre traces the primary.
        // Solve a1^3 (2 pi / P)^2 / G = M2^3 / (M1 + M2)^2.
        const double f = axis * axis * axis * 4 * _pi * _pi / (G * p * p);
        if (std::isfinite(f) && f > 0)
        {
            double low = 0, high = f + 2 * A->mass;
            for (int k = 0; k < 64; ++k)
            {
                const double mid = (low + high) / 2;
                const double fraction = mid / (A->mass + mid);
                if (mid * fraction * fraction < f) low = mid;
                else high = mid;
            }
            apply_orbital_mass(*s, high, "Hipparcos photocentre, negligible companion light", high < A->mass);
        }
    }
    estimate_catalog_absolute_magnitude(*s, false, s->mass > 0 && s->mass < A->mass);
    if (p > 0 && A->mass > 0 && s->mass > 0)
        s->orbit->semimajor_axis = std::cbrt(G * (A->mass + s->mass) * p * p / (4 * _pi * _pi));

    return true;
}

int CatalogReader::read_Hipparcos_catalog(CelestialObject **cels, int max)
{
    const json systems = stellar_system_catalog();
    std::string path = "catalogs" _FILESLASH "Hipparcos" _FILESLASH "hip_main.dat";
    char buffer[1024];
    char field[32];
    char Bonn[32], Cordoba[32], Cape[32];
    int num_read = 0;
    int offset, j;
    uint32_t HD, HIP;
    double f;
    Star *s, *A = nullptr;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    if (!hdcache)
    {
        hdcache = new Star*[MAX_HD+1];
        memset(hdcache, 0, sizeof(Star*)*(MAX_HD+1));
    }
    if (!hipcache)
    {
        hipcache = new Star*[MAX_HIP+1];
        memset(hipcache, 0, sizeof(Star*)*(MAX_HIP+1));
    }

    for (j=0; j<offset; j++)
    {
        if (cels[j]->typeclass() != class_star) continue;
        if (((Star*)cels[j])->HD) hdcache[((Star*)cels[j])->HD] = (Star*)cels[j];
        if (((Star*)cels[j])->HIP) hipcache[((Star*)cels[j])->HIP] = (Star*)cels[j];
        Star *dms = (Star*)cels[j];
        if (dms->Bonn_survey[0])
        {
            std::string k = bonn_survey_key(dms->Bonn_survey, dms->Bonn_survey_declination, dms->Bonn_survey_sequential, dms->Bonn_survey_sign);
            if (k.size() && !dmcache.count(k)) dmcache[k] = dms;
        }
    }

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 1020, fp))
    {
        //   9- 14  I6    ---     HIP       Identifier (HIP number)
        read_field_onebased(buffer, 9, 14, field);
        HIP = atoi(field);

        // 391-396  I6    ---     HD        [1/359083]? HD number <III/135>
        read_field_onebased(buffer, 391, 396, field);
        HD = atoi(field);

        double ra, dec;
        if (HIP > MAX_HIP || HD > MAX_HD || !catalog_icrs_position(buffer, ra, dec)) continue;

        // 398-429  Bonner/Cordoba/Cape Durchmusterung, parsed ahead of the existence check below so
        // it can serve as a fallback match key: a star loaded from Gliese under an old "Wo"/"NN"
        // designation (e.g. GJ 9827 / BD-02 5958) often carries neither HD nor HIP, so without this
        // it silently gets recreated as a second, planet-less duplicate under this record's HIP name.
        char dm_survey[3] = {0,0,0};
        char dm_sign = 0;
        int dm_decl = 0;
        unsigned int dm_seq = 0;
        read_field_onebased(buffer, 398, 407, Bonn);
        read_field_onebased(buffer, 409, 418, Cordoba);
        read_field_onebased(buffer, 420, 429, Cape);
        if (Cape[0] != ' ')
        {
            dm_survey[0] = 'C';
            dm_survey[1] = 'P';
            read_field_onebased(buffer, 421, 423, field);
            dm_sign = field[0];
            dm_decl = atoi(field);
            read_field_onebased(buffer, 424, 429, field);
            dm_seq = atoi(field);
        }
        else if (Cordoba[0] != ' ')
        {
            dm_survey[0] = 'C';
            dm_survey[1] = 'D';
            read_field_onebased(buffer, 410, 412, field);
            dm_sign = field[0];
            dm_decl = atoi(field);
            read_field_onebased(buffer, 413, 418, field);
            dm_seq = atoi(field);
        }
        else if (Bonn[0] != ' ')
        {
            dm_survey[0] = 'B';
            dm_survey[1] = 'D';
            read_field_onebased(buffer, 399, 401, field);
            dm_sign = field[0];
            dm_decl = atoi(field);
            read_field_onebased(buffer, 402, 407, field);
            dm_seq = atoi(field);
        }
        std::string dmkey = bonn_survey_key(dm_survey, dm_decl, dm_seq, dm_sign);

        s = nullptr;
        bool is_new = false;

        if (HD && hdcache && hdcache[HD]) s = (Star*)hdcache[HD];
        else if (HIP && hipcache && hipcache[HIP]) s = (Star*)hipcache[HIP];
        else if (dmkey.size() && dmcache.count(dmkey))
        {
            // A shared Durchmusterung entry can legitimately belong to two distinct stars; only accept the match if it doesn't contradict the HD/HIP number.
            Star *dmcand = dmcache[dmkey];
            if ((!dmcand->HD || !HD || dmcand->HD == HD) && (!dmcand->HIP || !HIP || dmcand->HIP == HIP))
                s = dmcand;
        }
        if (!s)
        {
            // There are only a handful with no V magnitude; omit them.
            read_field_onebased(buffer, 42, 46, field);
            if (!trim(field).size()) continue;
#if _filter_Hipparcos_stars_absmag
            double appmag = atof(field);
#endif

#if _filter_Hipparcos_stars_appmag
            f = atof(field);
            if (f > 9) continue;
#endif
#if _filter_Hipparcos_stars_absmag
            read_field_onebased(buffer, 80, 86, field);
            double parallax = atof(field);
            if (parallax <= 0) continue;
            double distance = (parallax > 0) ? (parsec / parallax * 1000) : light_year*1e4;
            double intrinsic_brightness = pow(magnbase, -appmag) * pow(fmax(AU, distance) / parsec / 10, 2);
            double absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;
            if (absolute_magnitude > 8.5) continue;
#endif
            s = new Star();
            is_new = true;
        }

        s->HD = HD;
        s->HIP = HIP;
        if (HD) hdcache[HD] = s;
        if (HIP) hipcache[HIP] = s;

        // 328-337  A10   ---     CCDM      CCDM identifier                          (H55)
        read_field_onebased(buffer, 328, 337, field);
        s->CCDM = trim(field);

        // BD/CoD/CPD already parsed above (dm_survey/dm_sign/dm_decl/dm_seq) for the existence check;
        // apply them to the resolved star and register/refresh the cross-catalog lookup entry.
        if (dm_survey[0])
        {
            s->Bonn_survey[0] = dm_survey[0];
            s->Bonn_survey[1] = dm_survey[1];
            s->Bonn_survey_sign = dm_sign;
            s->Bonn_survey_declination = dm_decl;
            s->Bonn_survey_sequential = dm_seq;
            if (dmkey.size() && !dmcache.count(dmkey)) dmcache[dmkey] = s;
        }

        //  80- 86  F7.2  mas     Plx       ? Trigonometric parallax
        read_field_onebased(buffer, 80, 86, field);
        f = atof(field) / 1000 / 3600 * fiftyseventh;
        if (f > 0)
        {
            // Fix for e.g. NN3254.
            if (!*(s->Gliese) || fabs(f - s->parallax) < 0.25 * fmin(f, s->parallax))
            {
                s->parallax = f;
                s->distance = (s->parallax > 0) ? (parsec / atof(field) * 1000) : light_year*1e4;
                s->distance_known = true;
            }
        }
        else if (!s->distance_known) s->distance = light_year*1e4;

        // Hipparcos and Tycho positions and motions are in ICRS at J1991.25.
        constexpr double mas_to_radians = fiftyseventh / 3600000;
        double pm_ra, pm_dec;
        read_field_onebased(buffer, 88, 95, field);
        if (parse_numeric_value(field, pm_ra)) pm_ra *= mas_to_radians;
        else pm_ra = s->proper_motion_RA * oneyear * cos(dec);
        read_field_onebased(buffer, 97, 104, field);
        if (parse_numeric_value(field, pm_dec)) pm_dec *= mas_to_radians;
        else pm_dec = s->proper_motion_decl * oneyear;
        set_icrs_astrometry(*s, ra, dec, 1991.25, pm_ra, pm_dec);

        //  42- 46  F5.2  mag     Vmag      ? Magnitude in Johnson V                  (H5)
        read_field_onebased(buffer, 42, 46, field);
        f = atof(field);
        if (trim(field).size())
        {
            char combined_flag[2];
            read_field_onebased(buffer, 273, 273, combined_flag);
            const bool combined_magnitude = combined_flag[0] == '*';
            const bool resolved_magnitude = !is_new && s->HR > 0 && s->get_component() &&
                std::isfinite(s->apparent_magnitude) && s->apparent_magnitude >= -40 && s->apparent_magnitude < 99;
            // H43 marks combined photometry. Combined AB light must not replace
            // a component magnitude already supplied by the Bright Star Catalogue.
            if (!combined_magnitude || !resolved_magnitude)
            {
                s->apparent_magnitude = f;
            }
            double intrinsic_brightness = pow(magnbase, -s->apparent_magnitude) * pow(fmax(AU, s->distance) / parsec / 10, 2);
            s->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;
        }

        // 246-251  F6.3  mag     B-V       ? Johnson B-V colour
        read_field_onebased(buffer, 246, 251, field);
        f = atof(field);
        if (parse_numeric_value(field, s->BV_color)) s->is_bv_observed = true;

        // 436-447  A12   ---     SpType    Spectral type
        read_field_onebased(buffer, 436, 447, field);
        // The main catalog assigns the spectrum of the hot companion to Almach.
        const std::string spectrum = HIP == 9640 && HD == 12533 ? "K2+IIb" : trim(field);
        const bool classified = s->spectral_type[0] && strpbrk(s->spectral_type, "IV");
        if (!spectrum.empty() && !(classified && spectrum.find("comp") != std::string::npos))
            strcpy(s->spectral_type, spectrum.c_str());

        s->gotta_be_named_something();
        s->estimate_radius();
        s->estimate_mass();
        s->update_location(J2000_TIME_T);
        if (is_new)
        {
            append_cel(s);
            offset++;
            mtx.lock();
            loading_msg = std::string("Loading Hipparcos Catalog... Added HIP") + std::to_string(s->HIP);
            mtx.unlock();
        }
        else
        {
            mtx.lock();
            loading_msg = std::string("Loading Hipparcos Catalog... Updated HIP") + std::to_string(s->HIP);
            mtx.unlock();
        }

        num_read++;
        if (offset >= max-2) break;

        mtx.lock();
        if (!(num_read % 123)) loading_msg = std::string("Loaded ") + std::to_string(num_read) + std::string(" objects from The Hipparcos Catalogue...");
        mtx.unlock();
    }

    fclose(fp);
    mtx.lock();
    loading_msg = "Building Hipparcos-CCDM Cross Reference...";
    mtx.unlock();
    path = "catalogs" _FILESLASH "Hipparcos" _FILESLASH "h_dm_com.dat";
    fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return num_read;

    while (fgets(buffer, 1020, fp))
    {
        //  43- 48  I6     ---     HIP      HIP number                               (DC8)
        read_field_onebased(buffer, 43, 48, field);
        HIP = atoi(field);
        if (!HIP || HIP > MAX_HIP || !hipcache[HIP]) continue;
        s = hipcache[HIP];

        //   1- 10  A10    ---     CCDM     CCDM number                              (DC1)
        read_field_onebased(buffer, 1, 10, field);
        s->CCDM = trim(field);

        if (is_visual_group(systems, s->CCDM)) continue;

        if (s->ccdm_compseq)
        {
            A = hipcache[HIP];
            if (A->seqno < 0 || cels[A->seqno] != A) A = hipcache[HIP] = nullptr;
            if (!A) continue;

            if (!A->multisys) A->set_component('A', A);
            s = A->multisys->get_member(buffer[40]);
            if (!s)
            {
                s = new Star();
                append_cel(s);
                offset++;
                if (offset >= max-2) return num_read++;
            }
            s->make_companion_of(A, buffer[40]);
            s->epoch = A->epoch;
        }

        //  38- 39  I2     ---     seq      Sequential component number             (DCM6)
        read_field_onebased(buffer, 38, 39, field);
        s->ccdm_compseq = atoi(field);

        if (s != hipcache[HIP])
        {
            //  50- 55  F6.3   mag     Hp       Magnitude of component                   (DC9)
            read_field_onebased(buffer, 50, 55, field);
            if (trim(field).size())
            {
                s->apparent_magnitude = atof(field);
                double intrinsic_brightness = pow(magnbase, -s->apparent_magnitude) * pow(fmax(AU, s->distance) / parsec / 10, 2);
                s->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;
            }
        }
        num_read++;
    }

    fclose(fp);
    mtx.lock();
    loading_msg = "Loading Hipparcos Binary Star Orbits...";
    mtx.unlock();
    path = "catalogs" _FILESLASH "Hipparcos" _FILESLASH "hip_dm_o.dat";
    fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return num_read;

    while (fgets(buffer, 1020, fp))
    {
        if (load_Hipparcos_orbit_line(buffer, cels, max, offset))
        {
            num_read++;
            if (num_read >= max-4)
            {
                return num_read;
            }
        }
    }

    fclose(fp);
    mtx.lock();
    loading_msg = "Loading Hipparcos Variable Stars...";
    mtx.unlock();
    path = "catalogs" _FILESLASH "Hipparcos" _FILESLASH "hip_va_1.dat";
    fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return num_read;

    while (fgets(buffer, 1020, fp))
    {
        //   1-  6  I6    ---   HIP         Identifier (HIP)
        read_field_onebased(buffer, 1, 6, field);
        HIP = atoi(field);
        if (!HIP || HIP > MAX_HIP || !hipcache[HIP]) continue;
        Star *s = hipcache[HIP];

        //  25- 30  A6    ---   VarType    *Variability type as in GCVS/NSV
        read_field_onebased(buffer, 25, 30, field);
        s->variability_type = trim(field);
        s->is_eclipsing_binary = is_eclipsing_type(field);

        //  34- 39  F6.3  mag   maxMag      Magnitude at max from curve fitting
        read_field_onebased(buffer, 34, 39, field);
        s->minmag = atof(field);

        //  43- 48  F6.3  mag   minMag      Magnitude at min from curve fitting
        read_field_onebased(buffer, 43, 48, field);
        s->maxmag = atof(field);

        //  57- 68  F12.7 d     Period      ? Mean period in days
        read_field_onebased(buffer, 57, 68, field);
        s->variability_period = atof(field) * oneday;

        //  77- 85  F9.4  d     Ep-2440000  ? Epoch (JD-2440000) of zero phase
        read_field_onebased(buffer, 77, 85, field);
        s->epoch_max_brightness = atof(field) + 2440000;

        //  93-104  A12   ---   VarName     Variable star name
        read_field_onebased(buffer, 93, 104, field);
        std::string sname = trim(field);
        std::replace(sname.begin(), sname.end(), '_', ' ');
        strcpy(s->name, sname.c_str());
        s->namelen = strlen(s->name);
    }

    fclose(fp);
    return num_read;
}

// GCVS 5.1, for the variables Hipparcos never fitted. It carries no HIP or HD column of its own,
// so stars are matched through the cross-identifications in crossid.dat.
int alienorum::CatalogReader::read_GCVS_catalog(CelestialObject **cels)
{
    if (!hipcache || !hdcache) return 0;

    char buffer[1024], field[256];
    std::string path = "catalogs" _FILESLASH "GCVS" _FILESLASH "crossid.dat";
    std::string path1 = "catalogs" _FILESLASH "GCVS" _FILESLASH "data";             // This catalog has to be a pain with the filenames.
    FILE *fp = fopen(path1.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + std::string(".gz");
        if (file_exists(gzpath.c_str()))
        {
            std::cout << "Extract " << gzpath << std::endl;
            extract_archive(gzpath.c_str());
            fp = fopen(path1.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    std::map<std::string, int> desig_HIP, desig_HD;
    while (fgets(buffer, 1020, fp))
    {
        //   1- 32  A32   ---   Name      Alternative name
        //      33  A1    ---   ---       [=]
        //  34- 59  A26   ---   VarName   Designation in the GCVS
        if (strlen(buffer) < 34 || buffer[32] != '=') continue;

        read_field_onebased(buffer, 34, 59, field);
        std::string var = squeeze_spaces(field);
        if (!var.size()) continue;

        read_field_onebased(buffer, 1, 32, field);
        std::string alt = squeeze_spaces(field);
        if (!alt.compare(0, 4, "Hip ")) desig_HIP[var] = atoi(alt.c_str() + 4);
        else if (!alt.compare(0, 3, "HD ")) desig_HD[var] = atoi(alt.c_str() + 3);
    }
    fclose(fp);

    path = "catalogs" _FILESLASH "GCVS" _FILESLASH "gcvs_cat.dat";
    fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + std::string(".gz");
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    int num_read = 0;
    while (fgets(buffer, 1020, fp))
    {
        if (strlen(buffer) < 127) continue;

        read_field_onebased(buffer, 9, 18, field);
        const std::string designation = squeeze_spaces(field);
        Star *s = nullptr;
        auto match = desig_HIP.find(designation);
        if (match != desig_HIP.end() && match->second > 0 && match->second <= MAX_HIP)
            s = hipcache[match->second];
        if (!s)
        {
            match = desig_HD.find(designation);
            if (match != desig_HD.end() && match->second > 0 && match->second <= MAX_HD)
                s = hdcache[match->second];
        }
        if (!s) continue;
        read_field_onebased(buffer, 42, 51, field);
        const std::string vartype = trim(field);
        if (s->variability_type.empty()) s->variability_type = vartype;
        if (s->variability_period) continue;              // Retain the Hipparcos light curve.

        //  89- 90  A2    ---   flt       The photometric system for magnitudes
        read_field_onebased(buffer, 89, 90, field);
        // if (trim(field) != "V") continue;                   // minmag/maxmag are visual everywhere else

        //     111  A1    ---   l_Period  [<>(] Code for upper or lower limits
        // 112-127  F16.10 d    Period    ? Period of the variable star
        if (strchr("<>(", buffer[110])) continue;           // a limit, or a mean cycle time
        read_field_onebased(buffer, 112, 127, field);
        double period = atof(field);
        if (period <= 0) continue;

        //  92-102  F11.5 d     Epoch     ? Epoch for maximum light, Julian days
        read_field_onebased(buffer, 92, 102, field);
        double epoch = atof(field);
        if (epoch <= 0) continue;                           // no phase to be had without one
        epoch += 2400000;                                   // the GCVS omits the leading 24

        //  42- 51  A10   ---   VarType   Type of variability
        // The epoch is of MINIMUM light for eclipsing, ellipsoidal, RV Tau, and RS CVn types, and
        // of maximum for everything else; half a period turns the one into the other.
        read_field_onebased(buffer, 42, 51, field);
        bool eclipsing = is_eclipsing_type(vartype.c_str());
        std::string primary = vartype;
        size_t vtlen = primary.find_first_of("/+:");
        if (vtlen != std::string::npos) primary.resize(vtlen);
        if ((!primary.empty() && primary[0] == 'E') || primary == "RS" || !primary.compare(0, 2, "RV"))
            epoch += period / 2;

        //      53  A1    ---   l_magMax  [<>(] Limit or amplitude symbol on magMax
        //  54- 59  F6.3  mag   magMax    ? Magnitude at maximum brightness
        if (strchr("<>(", buffer[52])) continue;
        read_field_onebased(buffer, 54, 59, field);
        if (!trim(field).size()) continue;
        double magmax = atof(field);

        //  63- 64  A2    ---   l_Min1    [< (]  Limit or amplitude symbol on Min1
        //  65- 70  F6.3  mag   Min1      ? Minimum I magnitude or amplitude
        //      74  A1    ---   ---       [)] ) if Min1 is an amplitude
        read_field_onebased(buffer, 65, 70, field);
        if (!trim(field).size()) continue;
        double min1 = atof(field);
        read_field_onebased(buffer, 63, 64, field);
        if (strchr(field, '<')) continue;                   // a faintest-seen limit, not a minimum
        if (strchr(field, '(') || buffer[73] == ')') min1 += magmax;    // Min1 is the amplitude

        s->minmag = magmax;
        s->maxmag = min1;
        s->variability_period = period * oneday;
        s->epoch_max_brightness = epoch;
        s->is_eclipsing_binary = eclipsing;
        num_read++;
    }

    fclose(fp);
    return num_read;
}

int alienorum::CatalogReader::read_Tycho_catalog(CelestialObject **cels, int max)
{
    std::string path = "catalogs" _FILESLASH "Hipparcos" _FILESLASH "tyc_main.dat";
    char buffer[1024];
    char field[32];
    int num_read = 0;
    uint32_t HD, HIP;
    std::string TYC;
    if (!hipcache) hipcache = new Star*[MAX_HIP+1]();
    if (!hdcache) hdcache = new Star*[MAX_HD+1]();
    for (ncelobjs = 0; cels[ncelobjs]; ++ncelobjs) {}

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 1020, fp))
    {
        //   3- 14  A12   ---     TYC      *TYC1-3 (TYC number)
        read_field_onebased(buffer, 3, 6, field);
        TYC = std::to_string(atoi(field));

        read_field_onebased(buffer, 8, 12, field);
        TYC += std::string("-") + std::to_string(atoi(field));

        read_field_onebased(buffer, 14, 14, field);
        TYC += std::string("-") + std::to_string(atoi(field));

        // 211-216  I6    ---     HIP       ? Hipparcos HIP number
        read_field_onebased(buffer, 211, 216, field);
        HIP = atoi(field);

        // 310-315  I6    ---     HD        [1/359083]? HD cat. <III/135>
        read_field_onebased(buffer, 310, 315, field);
        HD = atoi(field);

        if (ncelobjs >= max-1) break;
        double ra, dec;
        if (HIP > MAX_HIP || HD > MAX_HD || !catalog_icrs_position(buffer, ra, dec)) continue;
        if (HIP && hipcache[HIP]) continue;
        if (HD && hdcache[HD]) continue;
        // std::cout << buffer << std::endl;

        Star *s = new Star();
        s->HIP = HIP;
        s->HD = HD;
        std::string starname;

        if (HD) starname = std::string("HD") + std::to_string(HD);
        else if (HIP) starname = std::string("HIP") + std::to_string(HIP);
        else starname = std::string("TYC") + TYC;

        snprintf(s->name, sizeof(s->name), "%s", starname.c_str());

        //  42- 46  F5.2  mag     Vmag      ? Magnitude in Johnson V
        read_field_onebased(buffer, 42, 46, field);
        s->apparent_magnitude = atof(field);

        //  80- 86  F7.2  mas     Plx      *? Trigonometric parallax
        read_field_onebased(buffer, 80, 86, field);
        double f = atof(field) / 1000 / 3600 * fiftyseventh;
        if (f > 0)
        {
            s->parallax = f;
            s->distance = (s->parallax > 0) ? (parsec / atof(field) * 1000) : light_year*1e4;
            s->distance_known = true;
        }
        else s->distance = light_year*1e4;

        double intrinsic_brightness = pow(magnbase, -s->apparent_magnitude) * pow(fmax(AU, s->distance) / parsec / 10, 2);
        s->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;

        // Hipparcos and Tycho positions and motions are in ICRS at J1991.25.
        constexpr double mas_to_radians = fiftyseventh / 3600000;
        double pm_ra, pm_dec;
        read_field_onebased(buffer, 88, 95, field);
        if (parse_numeric_value(field, pm_ra)) pm_ra *= mas_to_radians;
        else pm_ra = s->proper_motion_RA * oneyear * cos(dec);
        read_field_onebased(buffer, 97, 104, field);
        if (parse_numeric_value(field, pm_dec)) pm_dec *= mas_to_radians;
        else pm_dec = s->proper_motion_decl * oneyear;
        set_icrs_astrometry(*s, ra, dec, 1991.25, pm_ra, pm_dec);

        // 246-251  F6.3  mag     B-V       ? Johnson B-V colour
        read_field_onebased(buffer, 246, 251, field);
        if (parse_numeric_value(field, s->BV_color)) s->is_bv_observed = true;

        s->update_location(simnow);
        s->mass = s->estimate_mass();
        s->volumetric_mean_radius = s->estimate_radius();
        s->temperature = s->estimate_temperature();
        s->origname = s->name;

        append_cel(s);
        if (HIP) hipcache[HIP] = s;
        if (HD) hdcache[HD] = s;
        num_read++;
    }

    fclose(fp);
    return num_read;
}

int alienorum::CatalogReader::read_Uranometria_catalog(CelestialObject **cels, int max)
{
    std::string catpath = "catalogs" _FILESLASH "Uranometria" _FILESLASH "catalog.dat";
    char buffer[1024];
    char field[32];
    int HD, Gould, num_read = 0;
    Star *s;

    FILE* fp = fopen(catpath.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = catpath + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(catpath.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 1020, fp))
    {
        //  66- 71  I6   ---     HD      ? Star number in the Henry Draper (HD) catalogue
        read_field_onebased(buffer, 66, 71, field);
        HD = atoi(field);

        if (!hdcache[HD]) continue;
        s = hdcache[HD];
        if (s == cels[0]) continue;

        //   3-  5  I3   ---     G       [1/393]? Number in printed Uranometria Argentina (blank if not in Gould Uranometria)
        read_field_onebased(buffer, 3, 5, field);
        Gould = atoi(field);
        if (!Gould) continue;

        s->GouldNo = Gould;

        //   7-  9  A3   ---     cst     Three letter abbreviation of the constellation name under which the star appears in the
        read_field_onebased(buffer, 7, 9, field);
        if (strlen(trim(field).c_str()))
        {
            strcpy(s->Gouldcons, field);
            if (!strlen(s->constellation)) strcpy(s->constellation, field);
        }
    }

    return num_read;
}

namespace
{
    std::vector<std::pair<std::string, std::string>> verified_duplicate_stars()
    {
        constexpr char prefix[] = "# Duplicate star ";
        std::ifstream input("starname.dat");
        std::vector<std::pair<std::string, std::string>> identities;
        for (std::string line; std::getline(input, line);)
        {
            if (line.compare(0, sizeof(prefix) - 1, prefix)) continue;
            std::istringstream fields(line.substr(sizeof(prefix) - 1));
            std::string duplicate, canonical;
            if (!(fields >> std::quoted(duplicate) >> std::quoted(canonical)) ||
                duplicate.empty() || canonical.empty() || duplicate == canonical) continue;
            identities.emplace_back(std::move(duplicate), std::move(canonical));
        }
        return identities;
    }

    std::string wd_key(std::string text)
    {
        const std::string wd = wd_identifier_key(text);
        if (!wd.empty()) return wd;
        std::string key;
        for (unsigned char c : text)
        {
            if (c > ' ')
            {
                key += static_cast<char>(std::toupper(c));
            }
        }
        if (key.compare(0, 6, "GLIESE") == 0)
        {
            key.replace(0, 6, "GJ");
        }
        else if (key.compare(0, 2, "GL") == 0)
        {
            key.replace(0, 2, "GJ");
        }
        if (key.compare(0, 2, "GJ") == 0 || key.compare(0, 2, "HD") == 0 ||
            key.compare(0, 3, "HIP") == 0)
        {
            const size_t first = key.compare(0, 3, "HIP") == 0 ? 3 : 2;
            while (first + 1 < key.size() && key[first] == '0' &&
                key[first + 1] >= '0' && key[first + 1] <= '9')
            {
                key.erase(first, 1);
            }
        }
        return key;
    }

    std::string wd_field(const std::string &line, size_t first, size_t last)
    {
        return first <= line.size() ? trim(line.substr(first - 1, last - first + 1)) : "";
    }

    double wd_number(const std::string &line, size_t first, size_t last)
    {
        const std::string text = wd_field(line, first, last);
        double value = 0;
        return parse_numeric_value(text, value) ? value : NAN;
    }

    struct WdMeasurement
    {
        double value = NAN;
        double quality = -1;

        void offer(double candidate, double rank)
        {
            // Equal-quality measurements use a stable numeric tie-break, independent of row order.
            if (std::isfinite(candidate) && (rank > quality ||
                (rank == quality && (!std::isfinite(value) || candidate < value))))
            {
                value = candidate;
                quality = rank;
            }
        }
    };

    struct WdRecord
    {
        std::string id, spectral;
        std::vector<std::string> aliases;
        WdMeasurement visual, absolute, bv, ub, temperature, parallax, velocity, motion, angle;
        double ra = NAN, dec = NAN;
    };

    double corrected_wd_parallax(const std::string& name, double arcseconds)
    {
        // The legacy catalog lists 575 mas for van Biesbroeck 3.
        // Holberg et al. (2016), table 1, give 65.74 mas.
        if (name == "WD0743-336" && arcseconds > 0.5) return 0.06574;
        // Gaia DR3 180702438220219904 is the visible companion HD 33959 C.
        if (name == "WD0512+326") return 0.01225648;
        // Gaia DR3 5020119579868434944 and the LP 356-87 component of LDS 1146.
        if (name == "WD0204-306") return 0.0341906;
        if (name == "WD0325+263") return 0.0132132;
        // Gaia DR3 matches to the legacy J2000 positions of LP 845-8 and KUV 05097+1649.
        if (name == "WD0858-220") return 0.01355176;
        if (name == "WD0509+168") return 0.0004672763;
        // CNS5 5453, Gaia DR3 6358158435541361792.
        if (name == "WD2159-754") return 0.0525934;
        return arcseconds;
    }

    double corrected_wd_visual_magnitude(const std::string& name, double visual)
    {
        // The bright legacy measurements belong to the neighboring red stars.
        if (name == "WD0204-306" && visual < 15) return 16.18;
        if (name == "WD0325+263" && visual < 15) return 17.20;
        if (name == "WD0858-220" && visual < 16) return 18.37;
        return visual;
    }

    struct WdGaiaRow
    {
        std::string name;
        uint64_t source = 0;
        double ra = NAN, dec = NAN, parallax = NAN, error = NAN;
        double pmra = NAN, pmdec = NAN, g = NAN, bp = NAN, rp = NAN;
    };

    bool wd_j2000_coordinates(std::string name, double &ra, double &dec)
    {
        if (name.compare(0, 3, "WDJ") == 0)
        {
            name.erase(0, 3);
        }
        else if (!name.empty() && name[0] == 'J')
        {
            name.erase(0, 1);
        }
        const size_t sign = name.find_first_of("+-", 4);
        if (sign == std::string::npos || sign < 6 || name.size() - sign < 7 ||
            name.find_first_not_of("0123456789.+-") != std::string::npos)
        {
            return false;
        }
        try
        {
            const auto seconds = [](const std::string &text)
            {
                const double value = std::stod(text);
                return text.find('.') == std::string::npos ? value / pow(10, static_cast<int>(text.size()) - 2) : value;
            };
            const int h = std::stoi(name.substr(0, 2)), m = std::stoi(name.substr(2, 2));
            const int d = std::stoi(name.substr(sign + 1, 2)), dm = std::stoi(name.substr(sign + 3, 2));
            const double sec = seconds(name.substr(4, sign - 4)), ds = seconds(name.substr(sign + 5));
            if (h >= 24 || m >= 60 || sec >= 60 || d > 90 || dm >= 60 || ds >= 60)
            {
                return false;
            }
            ra = (h + m / 60.0 + sec / 3600) * 15 * fiftyseventh;
            dec = (d + dm / 60.0 + ds / 3600) * fiftyseventh * (name[sign] == '-' ? -1 : 1);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    using WdGaiaIndex = std::unordered_map<int, std::vector<WdGaiaRow>>;

    int wd_gaia_cell(double ra, double dec)
    {
        const int x = static_cast<int>(floor(ra * fiftyseven)) % 360;
        const int y = std::clamp(static_cast<int>(floor(dec * fiftyseven + 90)), 0, 179);
        return y * 360 + (x + 360) % 360;
    }

    WdGaiaIndex wd_read_gaia(const std::string &path)
    {
        std::ifstream input(path);
        std::string line;
        WdGaiaIndex index;
        bool header = false;
        while (std::getline(input, line))
        {
            if (line.empty() || line[0] == '#')
            {
                continue;
            }
            std::vector<std::string> fields;
            std::istringstream row(line);
            std::string field;
            while (std::getline(row, field, '\t'))
            {
                fields.push_back(trim(field));
            }
            if (fields.size() != 9)
            {
                continue;
            }
            if (fields[0] == "WDJname")
            {
                header = fields[1] == "GaiaEDR3" && fields[2] == "Plx" && fields[3] == "e_Plx" &&
                    fields[4] == "pmRA" && fields[5] == "pmDE" && fields[6] == "Gmag" &&
                    fields[7] == "BPmag" && fields[8] == "RPmag";
                continue;
            }
            WdGaiaRow r;
            if (!header || fields[0].compare(0, 3, "WDJ") != 0 ||
                !wd_j2000_coordinates(fields[0], r.ra, r.dec))
            {
                continue;
            }
            const auto number = [&](size_t column)
            {
                return wd_number(fields[column], 1, fields[column].size());
            };
            char *end = nullptr;
            const std::string source = numeric_text(fields[1]);
            r.source = std::strtoull(source.c_str(), &end, 10);
            r.parallax = number(2);
            r.error = number(3);
            if (!r.source || !end || *end || !(r.parallax > 0))
            {
                continue;
            }
            r.name = fields[0];
            r.pmra = number(4);
            r.pmdec = number(5);
            r.g = number(6);
            r.bp = number(7);
            r.rp = number(8);
            index[wd_gaia_cell(r.ra, r.dec)].push_back(std::move(r));
        }
        return index;
    }

    WdGaiaIndex wd_load_gaia(const std::string &root, bool fetch)
    {
        const std::string path = root + "gaia_edr3.tsv";
        if (file_exists(path.c_str()))
        {
            return wd_read_gaia(path);
        }
        if (!fetch || radio_silence || abort_load)
        {
            return WdGaiaIndex();
        }
        // Compact projection of the complete Gaia WD candidate catalog; match only WD source
        // records, rather than adding the candidate population itself. Positions in WDJname
        // are already at epoch J2000. See CDS J/MNRAS/508/3877, note G1.
        const char *url = "https://vizier.cfa.harvard.edu/viz-bin/asu-tsv?"
            "-source=J%2FMNRAS%2F508%2F3877%2Fmaincat&"
            "-out=WDJname,GaiaEDR3,Plx,e_Plx,pmRA,pmDE,Gmag,BPmag,RPmag&"
            "-out.max=unlimited&Plx=%3E0";
        const std::string temporary = path + ".tmp";
        FILE *output = fopen(temporary.c_str(), "wb");
        CURL *curl = create_catalog_transfer(url);
        if (!output || !curl)
        {
            if (output)
            {
                fclose(output);
            }
            if (curl)
            {
                curl_easy_cleanup(curl);
            }
            return WdGaiaIndex();
        }
        std::cout << "Downloading Gaia white dwarf astrometry..." << std::endl;
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, output);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char *data, size_t size, size_t count, void *context) -> size_t
        {
            return fwrite(data, size, count, static_cast<FILE*>(context)) * size;
        });
        const CURLcode result = curl_easy_perform(curl);
        const bool written = fclose(output) == 0;
        curl_easy_cleanup(curl);
        WdGaiaIndex index;
        if (result == CURLE_OK && written)
        {
            index = wd_read_gaia(temporary);
        }
        std::error_code error;
        if (index.empty())
        {
            std::filesystem::remove(temporary, error);
            std::cerr << "Gaia WD download unavailable; retaining the original WD measurements." << std::endl;
        }
        else
        {
            std::filesystem::rename(temporary, path, error);
        }
        return index;
    }

    const WdGaiaRow *wd_gaia_match(const WdGaiaIndex &index, const WdRecord &record, double ra, double dec)
    {
        double radius = 30.0 / 3600 * fiftyseventh;
        for (const std::string &alias : record.aliases)
        {
            if (wd_j2000_coordinates(alias, ra, dec))
            {
                radius = 3.0 / 3600 * fiftyseventh;
                break;
            }
        }
        if (!std::isfinite(ra) || !std::isfinite(dec))
        {
            return nullptr;
        }
        const int cell = wd_gaia_cell(ra, dec), y = cell / 360, x = cell % 360;
        const int width = std::min(180, static_cast<int>(ceil(1 / fmax(0.0001, cos(dec)))));
        const WdGaiaRow *match = nullptr;
        for (int dy = -1; dy <= 1; dy++)
        {
            if (y + dy < 0 || y + dy > 179)
            {
                continue;
            }
            for (int dx = -width; dx <= width; dx++)
            {
                const auto found = index.find((y + dy) * 360 + (x + dx + 360) % 360);
                if (found == index.end())
                {
                    continue;
                }
                for (const WdGaiaRow &candidate : found->second)
                {
                    const double a = sin((candidate.dec - dec) / 2);
                    const double b = sin((candidate.ra - ra) / 2);
                    const double separation = 2 * asin(sqrt(std::clamp(a * a + cos(dec) * cos(candidate.dec) * b * b, 0.0, 1.0)));
                    if (separation <= radius)
                    {
                        if (match && match->source != candidate.source)
                        {
                            return nullptr;
                        }
                        match = &candidate;
                    }
                }
            }
        }
        return match;
    }

    void wd_source_coordinates(const WdRecord &r, double &ra, double &dec, double &pmra, double &pmdec)
    {
        if (std::isfinite(r.ra))
        {
            const double pm = std::isfinite(r.motion.value) ? r.motion.value * fiftyseventh / 3600 : 0;
            const double angle = r.angle.value * fiftyseventh;
            const double dra = pm ? pm * sin(angle) / fmax(1e-6, cos(r.dec)) : 0;
            const double ddec = pm ? pm * cos(angle) : 0;
            // Source positions are at B1950; propagate motion before precessing the frame.
            const double years = (catalog_j2000 - 2433282.42345905) / 365.25;
            convert_to_J2000(r.ra + dra * years, r.dec + ddec * years, 1950, ra, dec, true);
            double next_ra, next_dec;
            convert_to_J2000(r.ra + dra * (years + 1), r.dec + ddec * (years + 1), 1950, next_ra, next_dec, true);
            pmra = std::remainder(next_ra - ra, 2 * _pi) / oneyear;
            pmdec = (next_dec - dec) / oneyear;
        }
    }

    bool wd_observed_magnitude(double value)
    {
        return std::isfinite(value) && value >= -40 && value < 99;
    }

    bool wd_candidate(const Star *s)
    {
        return s->is_white_dwarf() ||
            (!s->spectral_type[0] && s->volumetric_mean_radius > 0 &&
             s->volumetric_mean_radius < 0.05 * solar_radius);
    }
}

int alienorum::CatalogReader::read_WD_catalog(CelestialObject **objects, int max, bool fetch_gaia)
{
    const std::string root = "catalogs" _FILESLASH "WD" _FILESLASH;
    const char *files[] =
    {
        "catalog.dat", "names.dat"
    };
    for (const char *name : files)
    {
        const std::string path = root + name;
        if (!file_exists(path.c_str()) && file_exists((path + ".gz").c_str()))
        {
            extract_archive((path + ".gz").c_str());
        }
    }
    std::ifstream catalog(root + "catalog.dat");
    std::ifstream names(root + "names.dat");
    if (!catalog || !names || !objects || max < 2)
    {
        return 0;
    }
    std::map<std::string, WdRecord> records;
    std::string line;
    while (std::getline(catalog, line))
    {
        const std::string number = wd_field(line, 2, 11);
        const std::string record_key = wd_identifier_key("WD" + number);
        if (record_key.empty())
        {
            continue;
        }
        const std::string id = "WD" + number;
        WdRecord &r = records[record_key];
        r.id = id;
        const std::string spectral = wd_field(line, 31, 40);
        if (!spectral.empty() && (r.spectral.empty() || spectral < r.spectral))
        {
            r.spectral = spectral;
        }
        const double h = wd_number(line, 13, 14), m = wd_number(line, 16, 17);
        const double sec = wd_number(line, 19, 20), d = wd_number(line, 23, 24);
        const double dm = wd_number(line, 26, 29);
        if (h >= 0 && h < 24 && m >= 0 && m < 60 && sec >= 0 && sec <= 60 &&
            d >= 0 && d <= 90 && dm >= 0 && dm < 60)
        {
            const double ra = (h + m / 60 + sec / 3600) * 15 * fiftyseventh;
            const double dec = (d + dm / 60) * fiftyseventh * (wd_field(line, 22, 22) == "-" ? -1 : 1);
            if (!std::isfinite(r.ra) || ra < r.ra || (ra == r.ra && dec < r.dec))
            {
                r.ra = ra;
                r.dec = dec;
            }
        }
        const std::string band = wd_field(line, 80, 81);
        const double quality = wd_field(line, 79, 79).empty() ? 2 : 1;
        if (band.empty() || band == "v")
        {
            const double v = wd_number(line, 73, 78);
            if (wd_observed_magnitude(v))
            {
                r.visual.offer(v, quality);
            }
        }
        r.visual.offer(wd_number(line, 104, 108), 0);
        const double bv = wd_number(line, 82, 87), ub = wd_number(line, 92, 97);
        if (bv >= -0.7 && bv <= 2)
        {
            r.bv.offer(bv, wd_field(line, 88, 88).empty() ? 2 : 1);
        }
        if (ub >= -2.5 && ub <= 1.4)
        {
            r.ub.offer(ub, wd_field(line, 98, 98).empty() ? 2 : 1);
        }
        const double absolute = wd_number(line, 146, 150);
        if (spectral.compare(0, 2, "DO") == 0)
        {
            r.temperature.offer(absolute * 1000, 0);
        }
        else if (wd_field(line, 151, 151) != "B" && absolute >= -5 && absolute <= 30)
        {
            r.absolute.offer(absolute, wd_field(line, 151, 151).empty() ? 2 : 1);
        }
        const double temperature = wd_number(line, 153, 155) * 1000;
        if (temperature > 0 && temperature <= 200000)
        {
            r.temperature.offer(temperature, 2);
        }
        const double plx = corrected_wd_parallax(id, wd_number(line, 200, 206));
        const double error = wd_number(line, 207, 210);
        if (plx > 0)
        {
            r.parallax.offer(plx, error > 0 ? 1 + plx * 1000 / error : 0);
        }
        r.velocity.offer(wd_number(line, 180, 186) * 1000, 1);
        const double motion = wd_number(line, 162, 167), angle = wd_number(line, 170, 174);
        if (motion >= 0 && (std::isfinite(angle) || motion == 0) && wd_field(line, 161, 161).empty())
        {
            const double rank = wd_field(line, 168, 168).empty() ? 2 : 1;
            // Keep the vector components from the same observation.
            if (rank > r.motion.quality || (rank == r.motion.quality && motion < r.motion.value))
            {
                r.motion.value = motion;
                r.motion.quality = rank;
                r.angle.value = std::isfinite(angle) ? angle : 0;
            }
        }
    }
    while (std::getline(names, line))
    {
        const auto found = records.find(wd_identifier_key("WD" + wd_field(line, 17, 26)));
        if (found != records.end())
        {
            found->second.aliases.push_back(wd_field(line, 1, 14));
        }
    }
    for (const auto& [alias, canonical] : verified_duplicate_stars())
    {
        const auto found = records.find(wd_identifier_key(canonical));
        if (found != records.end()) found->second.aliases.push_back(alias);
    }
    const WdGaiaIndex gaia_index = wd_load_gaia(root, fetch_gaia);
    std::unordered_map<uint64_t, std::vector<std::string>> gaia_records;
    for (const auto &entry : records)
    {
        double ra = NAN, dec = NAN, pmra = 0, pmdec = 0;
        wd_source_coordinates(entry.second, ra, dec, pmra, pmdec);
        const WdGaiaRow *match = wd_gaia_match(gaia_index, entry.second, ra, dec);
        if (match) gaia_records[match->source].push_back(entry.first);
    }
    // Published color targets can be absent from McCook-Sion. Their pinned Gaia
    // measurements also allow catalog generation without a Gaia download.
    std::map<std::string, WdGaiaRow> color_astrometry;
    std::ifstream colors("catalogs/WD_colors.dat");
    while (std::getline(colors, line))
    {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream row(line);
        std::string label, name, hex, method, token;
        if (!(row >> label >> name >> hex >> method)) continue;
        WdGaiaRow gaia;
        gaia.name = name;
        double distance_pc = NAN, visual = NAN, temperature = NAN;
        std::string spectral;
        std::vector<std::string> aliases;
        bool alternative = false, component = false;
        while (row >> token)
        {
            const size_t equal = token.find('=');
            if (equal == std::string::npos)
            {
                if (token == "alternative") alternative = true;
                else aliases.push_back(token);
                continue;
            }
            const std::string key = token.substr(0, equal), value = token.substr(equal + 1);
            const double number = wd_number(value, 1, value.size());
            if (key == "gaia_dr3")
            {
                char *end = nullptr;
                const std::string source = numeric_text(value);
                gaia.source = std::strtoull(source.c_str(), &end, 10);
                if (!end || *end) gaia.source = 0;
            }
            else if (key == "distance_pc") distance_pc = number;
            else if (key == "gaia_g") gaia.g = number;
            else if (key == "gaia_bp") gaia.bp = number;
            else if (key == "gaia_rp") gaia.rp = number;
            else if (key == "pmra_masyr") gaia.pmra = number;
            else if (key == "pmdec_masyr") gaia.pmdec = number;
            else if (key == "visual_mag") visual = number;
            else if (key == "temperature_k") temperature = number;
            else if (key == "spectral") spectral = value;
            else if (key == "unresolved_component") component = true;
        }
        if (alternative || component || !gaia.source || !(distance_pc > 0) ||
            !std::isfinite(distance_pc) || !wd_j2000_coordinates(name, gaia.ra, gaia.dec)) continue;
        gaia.parallax = 1000 / distance_pc;
        std::string key = wd_key(name);
        for (const auto &alias : aliases)
        {
            const auto found = records.find(wd_key(alias));
            if (found != records.end())
            {
                key = found->first;
                break;
            }
        }
        // A published target can already have a legacy record without a shared
        // printed alias. Reuse a unique Gaia identity before adding a new record.
        const auto original = gaia_records.find(gaia.source);
        if (records.find(key) == records.end() && original != gaia_records.end() && original->second.size() == 1)
        {
            key = original->second.front();
        }
        WdRecord &record = records[key];
        if (record.id.empty()) record.id = name;
        record.aliases.insert(record.aliases.end(), aliases.begin(), aliases.end());
        record.aliases.push_back(label);
        record.aliases.push_back(name);
        if (record.spectral.empty()) record.spectral = spectral;
        if (wd_observed_magnitude(visual)) record.visual.offer(visual, 1);
        if (temperature > 0) record.temperature.offer(temperature, 1);
        color_astrometry[record.id] = gaia;
    }
    // Retain previously matched Gaia parallaxes for legacy white dwarfs if
    // the WD service is offline. Only match a current, exact WD identifier.
    if (gaia_index.empty())
    {
        std::ifstream previous("catalogs/soles_alienorum.dat.previous");
        for (std::string row; std::getline(previous, row);)
        {
            if (row.size() < 655 || row.compare(472, 3, "WDJ")) continue;
            const auto id = trim(row.substr(455, 12));
            const auto found = records.find(wd_identifier_key(id));
            if (id.empty() || found == records.end() || found->second.id != id || color_astrometry.count(id)) continue;
            WdGaiaRow gaia;
            gaia.name = trim(row.substr(472, 40));
            gaia.source = std::strtoull(row.substr(513, 20).c_str(), nullptr, 10);
            gaia.parallax = std::atof(row.substr(213, 11).c_str()) * fiftyseven * 3600000;
            if (!gaia.source || !(gaia.parallax > 0) || !wd_j2000_coordinates(gaia.name, gaia.ra, gaia.dec)) continue;
            gaia.g = std::atof(row.substr(534, 18).c_str());
            gaia.pmra = std::atof(row.substr(177, 11).c_str()) * oneyear * fiftyseven * 3600000 * cos(gaia.dec);
            gaia.pmdec = std::atof(row.substr(189, 11).c_str()) * oneyear * fiftyseven * 3600000;
            color_astrometry.emplace(id, gaia);
        }
    }
    std::map<std::string, const WdGaiaRow*> gaia_matches;
    std::unordered_map<uint64_t, int> gaia_uses;
    std::unordered_map<uint64_t, std::string> color_owners;
    for (const auto &entry : color_astrometry) color_owners[entry.second.source] = entry.first;
    for (const auto &entry : records)
    {
        const WdRecord &r = entry.second;
        double ra = NAN, dec = NAN, pmra = 0, pmdec = 0;
        wd_source_coordinates(r, ra, dec, pmra, pmdec);
        const auto pinned = color_astrometry.find(r.id);
        const WdGaiaRow *match = pinned != color_astrometry.end() ?
            &pinned->second : wd_gaia_match(gaia_index, r, ra, dec);
        if (match)
        {
            const auto owner = color_owners.find(match->source);
            // An explicit published identity takes priority over ambiguous
            // positional associations with other legacy records.
            if (owner != color_owners.end() && owner->second != r.id) match = nullptr;
        }
        if (match)
        {
            gaia_matches[r.id] = match;
            gaia_uses[match->source]++;
        }
    }
    int unique_gaia = 0;
    for (const auto &entry : gaia_uses)
    {
        if (entry.second == 1)
        {
            unique_gaia++;
        }
    }
    std::cout << "Gaia WD cross-match: " << unique_gaia << " unique matches." << std::endl;

    std::unordered_map<std::string, std::vector<Star*>> identities;
    std::vector<Star*> existing_wd;
    int count = 0;
    const auto index_star = [&](Star *s)
    {
        const auto add = [&](const std::string &alias)
        {
            if (!alias.empty())
            {
                auto &matches = identities[wd_key(alias)];
                if (std::find(matches.begin(), matches.end(), s) == matches.end())
                {
                    matches.push_back(s);
                }
            }
        };
        add(s->name);
        add(s->WD);
        add(s->Gliese);
        add(s->gaia_wd_name);
        if (s->HD)
        {
            add("HD" + std::to_string(s->HD));
        }
        if (s->HIP)
        {
            add("HIP" + std::to_string(s->HIP));
        }
        add(bonn_survey_key(s->Bonn_survey, s->Bonn_survey_declination, s->Bonn_survey_sequential, s->Bonn_survey_sign));
        if (s->Bayer[0] && s->constellation[0])
        {
            add(std::string(s->Bayer) + s->constellation);
        }
        if (s->multisys && s->get_component() > 'A')
        {
            Star *a = s->multisys->get_member('A');
            if (a && a->HD)
            {
                add("HD" + std::to_string(a->HD) + s->get_component());
            }
            if (a && a->Bayer[0] && a->constellation[0])
            {
                add(std::string(a->Bayer) + a->constellation + s->get_component());
            }
            if (a && a->FlamsteedNo && a->constellation[0])
            {
                add(std::to_string(a->FlamsteedNo) + a->constellation + s->get_component());
            }
        }
    };
    for (; count < max && objects[count]; count++)
    {
        if (objects[count]->typeclass() == class_star)
        {
            Star *s = static_cast<Star*>(objects[count]);
            index_star(s);
            if (wd_candidate(s))
            {
                existing_wd.push_back(s);
            }
        }
    }
    if (count == max)
    {
        return 0;
    }
    int added = 0, updated = 0, deferred = 0, conflicts = 0;
    for (auto &entry : records)
    {
        WdRecord &r = entry.second;
        double ra = NAN, dec = NAN, pmra = 0, pmdec = 0;
        wd_source_coordinates(r, ra, dec, pmra, pmdec);
        const auto gaia_entry = gaia_matches.find(r.id);
        const WdGaiaRow *gaia = gaia_entry == gaia_matches.end() ? nullptr : gaia_entry->second;
        if (gaia && gaia_uses[gaia->source] != 1)
        {
            gaia = nullptr;
        }
        bool visual_estimated = false;
        if (gaia)
        {
            ra = gaia->ra;
            dec = gaia->dec;
            if (std::isfinite(gaia->pmra) && std::isfinite(gaia->pmdec))
            {
                pmra = gaia->pmra / (1000 * 3600) * fiftyseventh / oneyear / fmax(1e-6, cos(dec));
                pmdec = gaia->pmdec / (1000 * 3600) * fiftyseventh / oneyear;
            }
            const double quality = gaia->error > 0 ? gaia->parallax / gaia->error : 0;
            r.parallax.offer(gaia->parallax / 1000, 1 + quality);
            const double color = gaia->bp - gaia->rp;
            if (!wd_observed_magnitude(r.visual.value) && wd_observed_magnitude(gaia->g) && color > -0.5 && color < 5)
            {
                // ESA EDR3 documentation, table 5.7: G-V as a function of BP-RP.
                // This is an estimated V magnitude, never a measured V or an unlabelled G.
                const double g_minus_v = -0.02704 + 0.01424 * color - 0.2156 * color * color + 0.01426 * color * color * color;
                r.visual.offer(gaia->g - g_minus_v, 0);
                visual_estimated = true;
            }
            if (!wd_observed_magnitude(r.visual.value) && wd_observed_magnitude(gaia->g))
            {
                r.visual.offer(gaia->g, 0);
                visual_estimated = true;
            }
        }
        const auto nearby = [&](Star *s)
        {
            if (!std::isfinite(ra))
            {
                return true;
            }
            const double delta_ra = std::remainder(s->right_ascension - ra, 2 * _pi) * cos(dec);
            return hypot(delta_ra, s->declination - dec) < 10.0 / 60 * fiftyseventh;
        };
        std::vector<Star*> matches;
        r.aliases.push_back(r.id);
        for (const std::string &alias : r.aliases)
        {
            const auto found = identities.find(wd_key(alias));
            if (found == identities.end())
            {
                continue;
            }
            for (Star *s : found->second)
            {
                // A system identifier can denote the luminous primary rather than the WD.
                const bool same_wd = wd_key(s->WD) == wd_key(r.id) || wd_key(s->name) == wd_key(r.id);
                if (wd_candidate(s) && (same_wd || nearby(s)) &&
                    (!gaia || !s->gaia_source_id || s->gaia_source_id == gaia->source) &&
                    (s->WD.empty() || wd_key(s->WD) == wd_key(r.id)) &&
                    std::find(matches.begin(), matches.end(), s) == matches.end())
                {
                    matches.push_back(s);
                }
            }
        }
        if (matches.size() > 1)
        {
            conflicts++;
            std::cout << "WD identity conflict: " << r.id << std::endl;
            continue;
        }
        Star *s = matches.empty() ? nullptr : matches[0];
        if (!s && std::isfinite(ra))
        {
            // Require both positional and visual-photometric agreement for a coordinate match.
            // Keep ambiguous neighbors out of the catalog rather than creating duplicates.
            bool close = false;
            const bool color_target = color_astrometry.find(r.id) != color_astrometry.end();
            for (Star *other : existing_wd)
            {
                const bool coordinate_match = color_target ?
                    hypot(std::remainder(other->right_ascension - ra, 2 * _pi) * cos(dec),
                        other->declination - dec) < 3.0 / 3600 * fiftyseventh : nearby(other);
                if (other->WD.empty() && coordinate_match &&
                    (!gaia || !other->gaia_source_id || other->gaia_source_id == gaia->source))
                {
                    close = true;
                    if (wd_observed_magnitude(other->apparent_magnitude) &&
                        wd_observed_magnitude(r.visual.value) &&
                        fabs(other->apparent_magnitude - r.visual.value) <= 0.75)
                    {
                        matches.push_back(other);
                    }
                }
            }
            if (matches.size() == 1)
            {
                s = matches[0];
            }
            else if (close)
            {
                conflicts++;
                std::cout << "WD unresolved neighbor: " << r.id << std::endl;
                continue;
            }
        }
        r.visual.value = corrected_wd_visual_magnitude(r.id, r.visual.value);
        double distance = s && s->distance > 0 ? s->distance : NAN;
        if (!std::isfinite(distance) && r.parallax.value > 0)
        {
            distance = parsec / r.parallax.value;
        }
        if (!std::isfinite(distance) && wd_observed_magnitude(r.visual.value) && wd_observed_magnitude(r.absolute.value))
        {
            distance = parsec * 10 * pow(10, (r.visual.value - r.absolute.value) / 5);
        }
        if (!s && (!std::isfinite(ra) || !(distance > 0) ||
            (!wd_observed_magnitude(r.visual.value) && !wd_observed_magnitude(r.absolute.value)) || count >= max - 1))
        {
            deferred++;
            continue;
        }
        const bool fresh = !s;
        if (fresh)
        {
            s = new Star();
            snprintf(s->name, sizeof(s->name), "%s", r.id.c_str());
            s->has_custom_name = true;
            s->right_ascension = ra;
            s->declination = dec;
            s->proper_motion_RA = pmra;
            s->proper_motion_decl = pmdec;
            s->epoch = catalog_j2000;
            s->mass = 0.6 * solar_mass; // Explicit WD fallback, rather than a main-sequence estimate.
            added++;
        }
        else
        {
            updated++;
        }
        // The fixed-width WD field is reserved for legacy B1950 identifiers.
        // Full J2000 identities travel in the Gaia metadata instead.
        s->WD = r.id.compare(0, 3, "WDJ") == 0 ? "" : r.id;
        for (const auto &alias : r.aliases)
        {
            const std::string key = stellar_alias_key(alias);
            if (key.empty() || key.find('=') != std::string::npos ||
                key.rfind("GAIA", 0) == 0 || key.rfind("SDSS", 0) == 0 || key.rfind("2MASS", 0) == 0) continue;
            const auto canonical = records.find(wd_identifier_key(alias));
            if (canonical != records.end() && canonical->first != wd_identifier_key(r.id)) continue;
            s->add_catalog_alias(alias);
        }
        if (gaia)
        {
            s->gaia_wd_name = gaia->name;
            s->gaia_source_id = gaia->source;
            s->gaia_g_magnitude = gaia->g;
        }
        if (fresh || !s->spectral_type[0])
        {
            snprintf(s->spectral_type, sizeof(s->spectral_type), "%s", r.spectral.empty() ? "D" : r.spectral.c_str());
        }
        if ((fresh || !(s->distance > 0)) && std::isfinite(distance))
        {
            s->distance = distance;
            s->distance_known = r.parallax.value > 0;
            s->parallax = r.parallax.value > 0 ? r.parallax.value / 3600 * fiftyseventh : 0;
        }
        if (!wd_observed_magnitude(s->apparent_magnitude) && wd_observed_magnitude(r.visual.value))
        {
            s->apparent_magnitude = r.visual.value;
            s->apparent_magnitude_estimated = visual_estimated;
        }
        if ((fresh || !std::isfinite(s->absolute_magnitude) || s->absolute_magnitude >= 99) &&
            (wd_observed_magnitude(s->apparent_magnitude) || wd_observed_magnitude(r.absolute.value)))
        {
            s->absolute_magnitude = wd_observed_magnitude(s->apparent_magnitude) ?
                s->apparent_magnitude - 5 * log10(s->distance / (10 * parsec)) : r.absolute.value;
        }
        if (fresh && !wd_observed_magnitude(s->apparent_magnitude))
        {
            s->apparent_magnitude = s->absolute_magnitude + 5 * log10(s->distance / (10 * parsec));
            s->apparent_magnitude_estimated = true;
        }
        if (fresh)
        {
            if (std::isfinite(r.bv.value))
            {
                s->BV_color = r.bv.value;
                s->is_bv_observed = true;
            }
            if (std::isfinite(r.ub.value))
            {
                s->UB_color = r.ub.value;
            }
            s->radial_velocity = std::isfinite(r.velocity.value) ? r.velocity.value : 0;
        }
        if (!(s->temperature > 0))
        {
            s->temperature = r.temperature.value > 0 ? r.temperature.value :
                (std::isfinite(r.bv.value) ? Star::temperature_from_BV(r.bv.value) : 10000);
            s->wd_temperature_source = r.temperature.value > 0 ? "catalog" :
                (std::isfinite(r.bv.value) ? "BV" : "assumed");
        }
        if (fresh && !std::isfinite(r.bv.value))
        {
            s->estimate_BV(s->temperature);
        }
        if (fresh && !std::isfinite(r.ub.value))
        {
            s->estimate_UB(s->temperature);
        }
        if (fresh || !(s->volumetric_mean_radius > 0))
        {
            const double bolometric = s->absolute_magnitude + Star::bolometric_correction(s->temperature);
            const double luminosity = pow(magnbase, 4.74 - bolometric);
            const double radius = sqrt(luminosity) * pow(sun_temp / s->temperature, 2) * solar_radius;
            s->volumetric_mean_radius = std::isfinite(radius) && radius > 0.001 * solar_radius && radius < 0.1 * solar_radius ?
                radius : 0.012 * solar_radius;
        }
        if (fresh)
        {
            append_cel(s);
            count++;
            existing_wd.push_back(s);
        }
        s->update_location(simnow);
        index_star(s);
    }
    std::cout << "WD import: " << records.size() << " objects, " << added << " added, " << updated
              << " matched, " << deferred << " deferred, " << conflicts << " conflicts." << std::endl;
    return added + updated;
}

int alienorum::CatalogReader::read_cons_boundaries()
{
    std::string path = "catalogs" _FILESLASH "CBD" _FILESLASH "bound_20.dat";
    char buffer[1024];
    char field[32];
    int num_read = 0;
    int i, n = constellations.size();

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 1020, fp))
    {
        if (abort_load) { fclose(fp); return 0; }
        ConsBoundary cb;

        //  1- 11   F11.7   deg     RAdeg   [0/360] Right ascension in degrees (J2000)
        read_field_onebased(buffer, 1, 11, field);
        cb.RA = atof(field) * fiftyseventh;

        // 13- 23   F11.7   deg     DEdeg   [-86/89] Declination in degrees (J2000)
        read_field_onebased(buffer, 13, 23, field);
        cb.decl= atof(field) * fiftyseventh;

        // 25- 28   A4      ---     cst     Constellation abbreviation
        read_field_onebased(buffer, 25, 28, field);
        for (i=0; i<n; i++)
        {
            if (!strcasecmp(constellations[i].abbrev.c_str(), trim(field).c_str()))
            {
                constellations[i].bounds.push_back(cb);
                num_read++;
                break;
            }
        }
    }
    fclose(fp);

    for (i=0; i<n; i++)
    {
        if (abort_load) return 0;
        constellations[i].build_constellation_perimeter();
    }

    return num_read;
}

int CatalogReader::read_CCDM_catalog(CelestialObject **cels, int max)
{
    const json systems = stellar_system_catalog();
    std::string path = "catalogs" _FILESLASH "CCDM" _FILESLASH "ccdm.dat";
    char buffer[1024];
    char field[32];
    int num_read = 0;
    int offset;
    uint32_t HD, HIP;
    Star *s, *A = nullptr;
    std::string CCDM, CCDM_A;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);

    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 1020, fp))
    {
        //   2- 11  A10    ---     CCDM     (Catalogue of the Components of the Double and Multiple stars) identifier (1)
        read_field_onebased(buffer, 2, 11, field);
        CCDM = trim(field);
        if (is_visual_group(systems, CCDM)) continue;
        if (CCDM != CCDM_A) A = nullptr;

        //  99-104  A6     ---     HD       HD identifier
        read_field_onebased(buffer, 99, 104, field);
        HD = atoi(field);

        // 127-132  I6     ---     HIC      ? Hipparcos Input Catalogue (Turon et al., Cat. <I/196>) identifier (also HIP <I/239>)
        read_field_onebased(buffer, 127, 132, field);
        HIP = atoi(field);


        char refcomp = buffer[11], conccomp = buffer[12];
        if (refcomp == ' ') refcomp = 'A';

        s = nullptr;

        if (conccomp == 'A')
        {
            CCDM_A = CCDM;
            if (HIP && hipcache && hipcache[HIP]) A = hipcache[HIP];
            else if (HD && hdcache && hdcache[HD]) A = hdcache[HD];
        }
        else
        {
            if (HIP && hipcache && hipcache[HIP]) s = hipcache[HIP];
            else if (HD && hdcache && hdcache[HD]) s = hdcache[HD];
        }

        if (!A) continue;
        if (!A->multisys) A->set_component('A', A);
        A = A->multisys->get_member(refcomp);
        if (!A) continue;
        s = A->multisys->get_member(conccomp);

        if (!s)
        {
#if _ALLOW_CCDM_ADDITIONS
            s = new Star();

            append_cel(s);
            offset++;
#else
            continue;
#endif
        }
        if (s != A) s->make_companion_of(A, conccomp);

        // HD225034 fix
        if (!s->orbit && A->orbit && A->orbit->center == s)
        {
            Star *swap = A;
            A = s;
            s = swap;

            if (!A->has_custom_name)
            {
                strcpy(A->name, lop_component(A->name).c_str());
                A->namelen = strlen(A->name);
            }
            if (!s->has_custom_name)
            {
                s->assign_identifier_name();
                if (!trim(s->name).size() || !strcmp(trim(s->name).c_str(), A->name))
                    strcpy(s->name, (std::string(A->name) + std::string(" B")).c_str() );
                s->namelen = strlen(s->name);
            }
        }

        if (buffer[12] != s->name[strlen(s->name)-1]) continue;

        //  47- 49  A3     deg     theta    Position angle (degrees) (4)
        read_field_onebased(buffer, 47, 49, field);
        double theta = atof(field);
        if (!theta && *field >= 'A')
        {
            if (!strcmp(field, "N  ")) theta = 0;
            if (!strcmp(field, "NF ")) theta = 45;
            if (!strcmp(field, "F  ")) theta = 90;
            if (!strcmp(field, "SF ")) theta = 135;
            if (!strcmp(field, "S  ")) theta = 180;
            if (!strcmp(field, "SP ")) theta = 225;
            if (!strcmp(field, "P  ")) theta = 270;
            if (!strcmp(field, "NP ")) theta = 315;
        }
        theta *= fiftyseventh;

        //  50- 55  F6.1   arcsec  rho      ? angular separation of Comp along theta
        read_field_onebased(buffer, 50, 55, field);
        double asep = atof(field);
        double rho = asep;
        if (!rho) continue;
        rho /= (3600 * fiftyseven);

        // Fill in positional parameters based on angular separation
        s->right_ascension = A->right_ascension + rho * sin(theta) / std::max(1e-12, cos(A->declination));
        s->declination = A->declination + rho * cos(theta);

        s->location = A->location;                      // Copies local system reference frame
        s->epoch = A->epoch;
        s->update_location(simnow);

        // Estimate the semimajor axis
        if (!(s->orbit->semimajor_axis > 0))
            s->orbit->semimajor_axis = asep * A->distance / 206264.806;

        if (s->distance_known && s->distance > 0 && std::abs(s->apparent_magnitude) < 99)
            s->absolute_magnitude = s->apparent_magnitude - 5 * log10(s->distance / (10 * parsec));

        // TODO: For systems where both members are not already loaded,
        // can load additional members.

        //  57- 58  I2     ---     Obs      ? for component A: number of components; other component: number of measurements
        //  60- 63  F4.1   mag     Vmag     ? magnitude
        //  65- 66  A2     ---     Sp       Spectral type
        //  68- 72  I5    mas/yr   pmRA     ? annual proper motion in 0"001
        //  73- 77  I5    mas/yr   pmDE     ? annual proper motion in 0"001

        s->gotta_be_named_something();
        num_read++;

        if (A) A = A->multisys->get_member('A');

        mtx.lock();
        loading_msg = std::string("Loaded ") + std::to_string(num_read)
                      + std::string(" objects from Catalogue of the Components of Double and Multiple Stars...");
        mtx.unlock();
    }
    return num_read;
}

int CatalogReader::read_SB9_catalog(CelestialObject **cels, int max)
{
    const json systems = stellar_system_catalog();
    std::string path = "catalogs" _FILESLASH "SB9" _FILESLASH "main.dat";
    char buffer[1024];
    char field[32], Bonn, Bonn_sign, cen[5], comp[5];
    int num_read = 0;
    int Bonn_decl, i, n, found, offset;
    uint32_t HD, HIP, SB9, Bonn_seq;
    Star *s, *A, *B;
    double f;

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; cels[offset]; offset++);
    if (offset >= (max-1)) return num_read;

    while (fgets(buffer, 1020, fp))
    {
        //  52- 57  F6.3  mag     mag2    ? Magnitude of component 2
        read_field_onebased(buffer, 52, 57, field);
        if (!trim(field).size()) continue;

        HD = HIP = Bonn = 0;
        read_field_onebased(buffer, 104, 132, field);
        if (field[0] == 'H' && field[1] == 'I' && field[2] == 'P' && field[3] == ' ')
        {
            HIP = atoi(&field[4]);
        }
        else if (field[0] == 'H' && field[1] == 'D' && field[2] == ' ')
        {
            HD = atoi(&field[3]);
        }
        else if (field[0] == 'B' && field[1] == 'D')
        {
            Bonn = 'B';
            Bonn_sign = field[2];
            Bonn_decl = atoi(&field[2]);
            Bonn_seq = atoi(&field[6]);
        }
        else if (field[0] == 'C' && field[1] == 'D')
        {
            Bonn = 'C';
            Bonn_sign = field[2];
            Bonn_decl = atoi(&field[2]);
            Bonn_seq = atoi(&field[6]);
        }
        else if (field[0] == 'C' && field[1] == 'P')
        {
            Bonn = 'P';
            Bonn_sign = field[2];
            Bonn_decl = atoi(&field[2]);
            Bonn_seq = atoi(&field[6]);
        }

        if (!HD && !HIP && !Bonn) continue;

        //  36- 42  A7    ---     Comp    ? Component
        read_field_onebased(buffer, 36, 42, field);
        strcpy(field, trim(field).c_str());
        n = strlen(field);
        if (n < 2)
        {
            strcpy(cen, "A");
            strcpy(comp, "B");
        }
        else
        {
            cen[0] = field[0];
            cen[1] = 0;
            comp[0] = field[n-1];
            comp[1] = 0;
            if (comp[0] > 'a') comp[0] = comp[0] & 0x5f;
            if (!strcmp(field, "Aab")) strcpy(comp, "B");
        }

        found = -1;
        if (HIP && hipcache && hipcache[HIP])
        {
            A = hipcache[HIP];
        }
        else if (HD && hdcache && hdcache[HD])
        {
            A = hdcache[HD];
        }
        else
        {
            for (i=0; cels[i]; i++)
            {
                if (cels[i]->type != star) continue;
                s = (Star*)cels[i];

                n = strlen(s->name);
                if (n > 3 && s->name[n-2] == ' ' && s->name[n-1] != cen[0]) continue;

                if (HIP && (s->HIP == HIP)) found = i;
                else if (HD && (s->HD == HD)) found = i;
                else if (Bonn == 'B' && s->Bonn_survey[0] == 'B' && s->Bonn_survey[1] == 'D'
                         && s->Bonn_survey_sign == Bonn_sign
                         && s->Bonn_survey_declination == Bonn_decl
                         && s->Bonn_survey_sequential == Bonn_seq
                        ) found = i;
                else if (Bonn == 'C' && s->Bonn_survey[0] == 'C' && s->Bonn_survey[1] == 'D'
                         && s->Bonn_survey_sign == Bonn_sign
                         && s->Bonn_survey_declination == Bonn_decl
                         && s->Bonn_survey_sequential == Bonn_seq
                        ) found = i;
                else if (Bonn == 'P' && s->Bonn_survey[0] == 'C' && s->Bonn_survey[1] == 'P'
                         && s->Bonn_survey_sign == Bonn_sign
                         && s->Bonn_survey_declination == Bonn_decl
                         && s->Bonn_survey_sequential == Bonn_seq
                        ) found = i;
                if (found >= 0) break;
            }
            if (found < 0)
            {
                continue;
            }

            A = (Star*)cels[found];
            A->is_orbit_multiple = true;
            A->gotta_be_named_something();
            if (!A->distance_known) continue;
        }

        if (!A || has_explicit_system(systems, A->HD)) continue;
        if (!A->multisys) A->set_component('A', A);
        A = A->multisys->get_member(cen[0]);
        if (!A) continue;
        B = A->multisys->get_member(comp[0]);

        if (!B)
        {
            B = new Star();
            B->type = star;

            B->make_companion_of(A, comp[0]);
            B->absolute_magnitude = B->apparent_magnitude = 1e29;
            B->epoch = A->epoch;
            append_cel(B);
            offset++;
        }

        //   1-  4  I4    ---     Seq     System Number (SB8 number when Seq<=1469)
        read_field_onebased(buffer, 1, 4, field);
        SB9 = atoi(field);

        B->SB9 = SB9;

        //  52- 57  F6.3  mag     mag2    ? Magnitude of component 2
        read_field_onebased(buffer, 52, 57, field);
        double measured;
        if (parse_numeric_value(field, measured))
        {
            B->apparent_magnitude = measured;
            if (B->distance > 0) B->absolute_magnitude = measured - 5 * log10(B->distance / (10 * parsec));
        }

        //  93-102  A10   ---     Sp2     MK Spectral type component 2
        read_field_onebased(buffer, 93, 102, field);
        strcpy(B->spectral_type, trim(field).c_str());
        if (found < 0) B->estimate_BV();

        B->gotta_be_named_something();
        if (B->spectral_type[0] || B->is_bv_observed)
        {
            if (!(B->mass > 0)) B->estimate_mass();
            if (!(B->volumetric_mean_radius > 0)) B->estimate_radius();
        }
    }
    fclose(fp);

    path = "catalogs" _FILESLASH "SB9" _FILESLASH "orbits.dat";
    fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    while (fgets(buffer, 1020, fp))
    {
        //   1-  4  I4    ---     Seq     System Number, as in "main.dat"
        read_field_onebased(buffer, 1, 4, field);
        SB9 = atoi(field);

        found = -1;
        for (i=0; cels[i]; i++)
        {
            if (cels[i]->type != star) continue;
            if (!cels[i]->orbit) continue;
            s = (Star*)cels[i];
            if (s->SB9 == SB9) found = i;
            if (found >= 0) break;
        }

        if (found < 0) continue;
        B = (Star*)cels[found];

        //   8- 23  F16.9 d       Per     [0.05,116675] Period
        read_field_onebased(buffer, 8, 23, field);
        B->orbit->period = atof(field)*oneday;

        //  42- 57  F16.8 d       T0      ? Periastron time (JD)
        read_field_onebased(buffer, 42, 57, field);
        B->orbit->epoch = atof(field);
        B->orbit->ascending_node = B->orbit->mean_anomaly = 0;

        //  79- 89  F11.9 ---     e       Orbital eccentricity
        read_field_onebased(buffer, 79, 89, field);
        B->orbit->eccentricity = atof(field);

        // 104-112  F9.4  deg     omega   [-359,360]? Argument of periastron {omega}
        read_field_onebased(buffer, 104, 112, field);
        B->orbit->arg_periapsis = atof(field)*fiftyseventh;
        B->orbit->mean_anomaly -= B->orbit->arg_periapsis;

        // a(*)sin i (expressed in km) can be computed from the Fortran formula
        // 13751 * sqrt(1-e*e) * K(*) * P
        // 124-133  F10.5 km/s    K1      ? Velocity amplitude of primary
        read_field_onebased(buffer, 124, 133, field);
        f = atof(field);
        const double K1 = f;
        B->orbit->semimajor_axis = (13751000 / oneday)              // convert to m/s
                                   * sqrt(1.0 - B->orbit->eccentricity*B->orbit->eccentricity)
                                   * f
                                   * B->orbit->period;

        // Star A is held stationary with B orbiting it, so the two semimajor axes are summed to
        // get the distance between the stars.
        // 148-157  E10.5 km/s    K2      ? Velocity amplitude of secondary
        read_field_onebased(buffer, 148, 157, field);
        f = atof(field);
        B->orbit->semimajor_axis += (13751000 / oneday)             // convert to m/s
                                    * sqrt(1.0 - B->orbit->eccentricity*B->orbit->eccentricity)
                                    * f
                                    * B->orbit->period;

        // Both velocity amplitudes share sin(i), so their ratio is independent
        // of inclination. The projected separation alone cannot give total mass.
        auto* primary = B->orbit->center;
        if (primary && primary->mass > 0 && !(B->mass > 0) && K1 > 0 && f > 0)
        {
            apply_orbital_mass(*B, primary->mass * K1 / f, "SB9 velocity ratio and primary mass");
        }

        num_read++;
        if (offset >= (max-1))
        {
            fclose(fp);
            return num_read;
        }

        mtx.lock();
        if (!(num_read % 123)) loading_msg = std::string("Loaded ") + std::to_string(num_read)
                                                 + std::string(" objects from Stellar Binaries Catalogue...");
        mtx.unlock();
    }
    fclose(fp);

    return num_read;
}

static void apply_asteroid_physical_properties(Planet& asteroid, const json& record)
{
    const auto number = [&](const char* key, double& target, double scale = 1)
    {
        const auto field = record.find(key);
        if (field != record.end() && field->is_number()) target = field->get<double>() * scale;
    };
    number("GeometricAlbedo", asteroid.albedo);
    number("ABSMG", asteroid.absolute_magnitude);
    number("VolMeanRad", asteroid.volumetric_mean_radius);
    if (const auto spin = record.find("RotationPeriod"); spin != record.end() && spin->is_number())
    {
        asteroid.sidereal_rotational_period = spin->get<double>();
        asteroid.estimated_rotation_period = 0;
    }
    if (record.contains("Mass")) number("Mass", asteroid.mass, 1000);
    else if (record.contains("AsteroidRadiusSource"))
        asteroid.mass = 1853000 * sphere_volume(asteroid.volumetric_mean_radius);
}

bool CatalogReader::load_asteroid(AstorbRow *r, char *buffer)
{
    std::string path = "catalogs" _FILESLASH "astorb" _FILESLASH "astorb.dat";
    uint32_t asno;
    int _year, _month, _day;
    float absmagn;
    char field[32];
    bool delete_buffer = false;

    if (!buffer)
    {
        FILE* fp = fopen(path.c_str(), "rb");
        if (!fp) return false;
        buffer = new char[1024];
        delete_buffer = true;

        bool found = false;
        while (fgets(buffer, 1020, fp))
        {
            //   1-  6  I6    ---     Planet    [1,]?+ Asteroid number (blank if unnumbered)
            read_field_onebased(buffer, 1, 6, field);
            asno = atoi(field);
            if (r->number == asno) found = true;

            //   8- 25  A18   ---     Name      Name or preliminary designation.
            read_field_onebased(buffer, 8, 25, field);
            if (!strcmp(r->name.c_str(), trim(field).c_str())) found = true;

            //  60- 64  F5.1  km      Diam      ? IRAS diameter (see E.F.Tedesco, pp.1151-1161; catalog <II/190>)
            read_field_onebased(buffer, 60, 64, field);
            r->diam = atof(field);

            // 148-157  F10.6 deg     i         Inclination (3)
            read_field_onebased(buffer, 148, 157, field);
            r->incl = atof(field);

            // 169-181  F13.8 AU      a         ? Semimajor axis (3)
            read_field_onebased(buffer, 169, 181, field);
            r->sma = atof(field);

            if (found) break;
        }
        fclose(fp);
        if (!found)
        {
            delete[] buffer;
            return false;
        }
    }

    //  43- 47  F5.2  mag     H         Absolute magnitude H parameter (1)
    read_field_onebased(buffer, 43, 47, field);
    absmagn = atof(field);

    Planet *p = new Planet();
    r->cel = p;
    p->type = rocky;
    p->asteroid_no = r->number;
    p->location = cels[0]->location;
    p->cenobj = cels[0];
    p->orbit = new Orbit();
    p->orbit->center = cels[0];
    strcpy(p->name, r->name.c_str());
    p->namelen = strlen(p->name);
    p->absolute_magnitude = absmagn;

    //  55- 58  F4.2  mag     B-V       ? Color index (see E.F.Tedesco, pp.1090-1138)
    read_field_onebased(buffer, 55, 58, field);
    if (parse_numeric_value(field, p->BV_color)) p->is_bv_observed = true;
    else p->BV_color = 0.71;                            // typical value for asteroids

    p->volumetric_mean_radius = r->diam * 500;
    if (!p->volumetric_mean_radius)
    {
        p->albedo = 0.1;
        p->volumetric_mean_radius = 664500 * pow(10, -absmagn / 5) / sqrt(p->albedo);
    }
    assert(!isinf(p->volumetric_mean_radius));
    p->mass = sphere_volume(p->volumetric_mean_radius) * 1853000;  // Representative icy-rocky bulk density.

    // 107-114  A8 "YYYYMMDD" Epoch     Epoch of osculation, yyyymmdd (TDT) (2)
    read_field_onebased(buffer, 107, 110, field);
    _year = atoi(field);
    read_field_onebased(buffer, 111, 112, field);
    _month = atoi(field);
    read_field_onebased(buffer, 113, 114, field);
    _day = atoi(field);

    std::tm epoch = {};
    epoch.tm_year = _year - 1900;
    epoch.tm_mon = _month - 1;
    epoch.tm_mday = _day;
#ifdef _WIN32
    const time_t t = _mkgmtime(&epoch);
#else
    const time_t t = timegm(&epoch);
#endif
    p->epoch = p->orbit->epoch = J2000 + (double(t) - J2000_TIME_T) / oneday;

    // 116-125  F10.6 deg     M         Mean anomaly (3)
    read_field_onebased(buffer, 116, 125, field);
    p->orbit->mean_anomaly = atof(field) * fiftyseventh;

    // 127-136  F10.6 deg     omega     Argument of perihelion (3)
    read_field_onebased(buffer, 127, 136, field);
    p->orbit->arg_periapsis = atof(field) * fiftyseventh;

    // 138-147  F10.6 deg     Omega     Longitude of ascending node (3)
    read_field_onebased(buffer, 138, 147, field);
    p->orbit->ascending_node = atof(field) * fiftyseventh;

    p->orbit->inclination = r->incl * fiftyseventh;

    // 159-168  F10.8 ---     e         Eccentricity (3)
    read_field_onebased(buffer, 159, 168, field);
    p->orbit->eccentricity = atof(field);

    p->orbit->semimajor_axis = r->sma * AU;
    p->orbit->period = sqrt(r->sma*r->sma*r->sma) * oneyear;

    // Issue #58: Add default parameters for asteroids.
    p->estimate_albedo();
    if (!p->volumetric_mean_radius)
    {
        // Based on 163693 Atira. Ideally, this equation should use the estimated albedo and
        // #defined constants instead of hard coding it.
        p->volumetric_mean_radius = 8.74e+6 * sqrt(pow(magnbase, -p->absolute_magnitude));
        assert(!isinf(p->volumetric_mean_radius));
    }
    if (!p->mass) p->mass = 2.0e+6 * sphere_volume(p->volumetric_mean_radius);
    p->estimate_rotation();
    if (!p->albedo) p->estimate_albedo_and_absmagn();

    if (delete_buffer && r->number)
    {
        std::ifstream supplemental("catalogs/planets.json");
        const auto records = json::parse(supplemental, nullptr, false);
        if (records.is_array())
        {
            for (const auto& record : records)
            {
                if (record.value("AsteroidNumber", 0u) == r->number)
                    apply_asteroid_physical_properties(*p, record);
            }
        }
    }

    append_cel(p);
    if (delete_buffer) delete[] buffer;
    return true;
}

int CatalogReader::read_astorb_catalog(CelestialObject **cels, int max)
{
    std::string path = "catalogs" _FILESLASH "astorb" _FILESLASH "astorb.dat";
    char buffer[1024];
    char field[32];
    int asno, num_read = 0, offset;
    AstorbRow row;
    float absmagn;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    while (fgets(buffer, 1020, fp))
    {
        row.cel = nullptr;

        //   8- 25  A18   ---     Name      Name or preliminary designation.
        read_field_onebased(buffer, 8, 25, field);
        row.name = trim(field);

        //   1-  6  I6    ---     Planet    [1,]?+ Asteroid number (blank if unnumbered)
        read_field_onebased(buffer, 1, 6, field);
        row.number = asno = atoi(field);

        //  43- 47  F5.2  mag     H         Absolute magnitude H parameter (1)
        read_field_onebased(buffer, 43, 47, field);
        absmagn = atof(field);

        //  60- 64  F5.1  km      Diam      ? IRAS diameter (see E.F.Tedesco, pp.1151-1161; catalog <II/190>)
        read_field_onebased(buffer, 60, 64, field);
        row.diam = atof(field);

        // 148-157  F10.6 deg     i         Inclination (3)
        read_field_onebased(buffer, 148, 157, field);
        row.incl = atof(field);

        // 169-181  F13.8 AU      a         ? Semimajor axis (3)
        read_field_onebased(buffer, 169, 181, field);
        row.sma = atof(field);

        if (!asno)
        {
            astorb.push_back(row);
            continue;
        }

        if ((asno > 4 || absmagn >= 8)
                && asno != 55 && asno != 89 && asno != 105 && asno != 116 && asno != 490 && asno != 742 && asno != 896
                && asno != 1001 && asno != 1006 && asno != 1134 && asno != 1143 && asno != 1221 && asno != 1388 && asno != 1404 && asno != 1421
                && asno != 1566 && asno != 1604 && asno != 1691 && asno != 1693 && asno != 1709 && asno != 1741 && asno != 1772 && asno != 1776 && asno != 1789
                && asno != 1790 && asno != 1791 && asno != 1814 && asno != 1815 && asno != 1823 && asno != 1862 && asno != 1964 && asno != 1991
                && asno != 2000 && asno != 2001 && asno != 2002 && asno != 2060 && asno != 2062 && asno != 2069 && asno != 2101 && asno != 2161
                && asno != 2244 && asno != 2247 && asno != 2309 && asno != 2322 && asno != 2362 && asno != 2476 && asno != 2675 && asno != 2688
                && asno != 2709 && asno != 2769 && asno != 2801 && asno != 2807 && asno != 2810 && asno != 2830 && asno != 2937 && asno != 2985 && asno != 2999
                && asno != 3130 && asno != 3142 && asno != 3153 && asno != 3163 && asno != 3313 && asno != 3350 && asno != 3351 && asno != 3352
                && asno != 3353 && asno != 3354 && asno != 3355 && asno != 3356 && asno != 3366 && asno != 3412 && asno != 3524 && asno != 3534
                && asno != 3600 && asno != 3768 && asno != 3838 && asno != 3895 && asno != 3905 && asno != 3948
                && asno != 4062 && asno != 4147 && asno != 4169 && asno != 4179 && asno != 4180 && asno != 4221 && asno != 4330 && asno != 4337
                && asno != 4444 && asno != 4457 && asno != 4500 && asno != 4513 && asno != 4628 && asno != 4659 && asno != 4716 && asno != 4804 && asno != 4987
                && asno != 5000 && asno != 5020 && asno != 5370 && asno != 5471 && asno != 5535 && asno != 5668 && asno != 5747 && asno != 5773
                && asno != 5790 && asno != 5803 && asno != 5811
                && asno != 6006 && asno != 6032 && asno != 6123 && asno != 6143 && asno != 6186 && asno != 6433 && asno != 6469 && asno != 6470
                && asno != 6471 && asno != 6486 && asno != 6493 && asno != 6701 && asno != 6714 && asno != 6826 && asno != 6875 && asno != 6914 && asno != 6999
                && asno != 7000 && asno != 8000 && asno != 50000 && asno != 90377 && asno != 90482 && asno != 134340 && asno != 136108 && asno != 136199
                && asno != 136472 && asno != 163693 && asno != 486958 && asno != 541132
           )
        {
            astorb.push_back(row);
            continue;
        }

        load_asteroid(&row, buffer);

        astorb.push_back(row);
        num_read++;
        offset++;
        if (offset >= (max-1))
        {
            fclose(fp);
            return num_read;
        }
    }

    fclose(fp);
    return num_read;
}

// The IMCCE catalog names a comet twice: an IAU code ("1P", "C/1995 O1") and a discoverer's name
// that repeats the code's own letter ("P/Halley", "McNaught"). Put the two together the way the
// IAU writes them, so that a numbered periodic comet reads 1P/Halley and a one-visit comet reads
// C/1995 O1 (Hale-Bopp). Necessary and not merely tidy: there are sixty-odd comets in this file
// whose discoverer's name is nothing but "McNaught", and a picker full of them would be useless.
static std::string comet_display_name(std::string code, std::string name)
{
    // Drop the leading "P/", "C/", "D/" or "A/" the name field repeats from the code.
    size_t slash = name.find('/');
    if (slash != std::string::npos && slash <= 2)
    {
        bool letters = true;
        for (size_t i=0; i<slash; i++) if (!isalpha((unsigned char)name[i])) letters = false;
        if (letters) name = name.substr(slash+1);
    }

    if (!code.size()) return name;
    if (!name.size()) return code;

    // A bare number-and-letter code is the front half of the comet's name; a full provisional
    // designation is the whole of it, and the discoverer goes in brackets after.
    if (code.find('/') == std::string::npos) return code + "/" + name;
    return code + " (" + name + ")";
}

bool CatalogReader::load_comet(CometRow *r, char *buffer)
{
    std::string path = "catalogs" _FILESLASH "comets" _FILESLASH "comets.dat";
    char field[64];
    bool delete_buffer = false;

    if (!buffer)
    {
        FILE* fp = fopen(path.c_str(), "rb");
        if (!fp) return false;
        buffer = new char[1024];
        delete_buffer = true;

        bool found = false;
        while (fgets(buffer, 1020, fp))
        {
            //  18- 29  A12   ---        Code    IAU code for the comet
            read_field_onebased(buffer, 18, 29, field);
            if (r->code.size() && r->code == trim(field)) found = true;
            if (found) break;
        }
        fclose(fp);
        if (!found)
        {
            delete[] buffer;
            return false;
        }
    }

    Comet *c = new Comet();
    r->cel = c;
    c->location = cels[0]->location;
    c->cenobj = cels[0];
    c->orbit = new Orbit();
    c->orbit->center = cels[0];

    read_field_onebased(buffer, 18, 29, field);
    c->designation = trim(field);
    read_field_onebased(buffer, 39, 66, field);
    std::string dispname = comet_display_name(c->designation, trim(field));
    memset(c->name, 0, name_max_len);
    strncpy(c->name, dispname.c_str(), name_max_len-1);

    // 343-365 E23.15 d          T0      Date of perihelion (3)
    read_field_onebased(buffer, 343, 365, field);
    double T0 = atof(field);

    // 367-389 E23.15 AU         q       Perihelion distance (3)
    read_field_onebased(buffer, 367, 389, field);
    double q_au = atof(field);

    // 391-413 E23.15 ---        e       Orbit eccentricity (3)
    read_field_onebased(buffer, 391, 413, field);
    double e = atof(field);

    // 415-437 E23.15 deg        omega   Argument of perihelion (3)
    read_field_onebased(buffer, 415, 437, field);
    c->orbit->arg_periapsis = atof(field) * fiftyseventh;

    // 439-461 E23.15 deg        Omega   Longitude of orbital node (3)
    read_field_onebased(buffer, 439, 461, field);
    c->orbit->ascending_node = atof(field) * fiftyseventh;

    // 463-485 E23.15 deg        i       Inclination of the orbit (3)
    read_field_onebased(buffer, 463, 485, field);
    c->orbit->inclination = atof(field) * fiftyseventh;

    // 487-521: the two light curves: total and nucleus.
    read_field_onebased(buffer, 487, 491, field);    c->H1 = atof(field);
    read_field_onebased(buffer, 493, 497, field);    c->R1 = atof(field);
    read_field_onebased(buffer, 499, 503, field);    c->D1 = atof(field);
    read_field_onebased(buffer, 505, 509, field);    c->H2 = atof(field);
    read_field_onebased(buffer, 511, 515, field);    c->R2 = atof(field);
    read_field_onebased(buffer, 517, 521, field);    c->D2 = atof(field);

    if (q_au <= 0) q_au = 1;
    c->orbit->eccentricity = e;
    c->orbit->periapsis_distance = q_au * AU;
    c->orbit->T_periapsis = T0;

    // Anchoring the epoch on the perihelion passage lets the mean anomaly be exactly zero, which
    // is the one value it is known to take, and spares the closed-orbit path any conversion at
    // all: it counts from the epoch, and the epoch is now the moment the comet rounded the Sun.
    c->epoch = c->orbit->epoch = T0;
    c->orbit->mean_anomaly = 0;

    if (e < 1)
    {
        double a_au = q_au / (1.0 - e);
        c->orbit->semimajor_axis = a_au * AU;
        c->orbit->period = sqrt(a_au*a_au*a_au) * oneyear;
    }
    else
    {
        // No period, and no semimajor axis either -- but the culling code measures objects against
        // orbit->semimajor_axis to decide whether they are worth drawing, so give it the size of
        // the hyperbola rather than a zero that would read as "sitting on top of its star". A
        // parabola has no such size at all, hence the ceiling, which is far enough out that
        // nothing is ever culled by it.
        c->orbit->period = 0;
        double scale = (e > 1) ? (q_au / (e - 1.0)) : 0;
        if (!(scale > 0) || scale > 1e+7) scale = 1e+7;
        c->orbit->semimajor_axis = scale * AU;
    }

    // Nothing in the catalog says how big the nucleus is, so read it off the nucleus magnitude by
    // the usual diameter-albedo relation, at the 4% albedo of cometary ice and soot -- among the
    // darkest surfaces in the solar system. Halley comes out near 12 km against a measured 5.5,
    // which is the right order for a body the relation assumes is a sphere and which is in fact a
    // 15-by-8-kilometer peanut.
    double h_nucleus = c->H2 ? c->H2 : 14.0;
    c->volumetric_mean_radius = 0.5 * 1329000.0 / sqrt(0.04) * pow(10, -0.2 * h_nucleus);
    if (c->volumetric_mean_radius < 100) c->volumetric_mean_radius = 100;
    assert(!isinf(c->volumetric_mean_radius));

    c->mass = sphere_volume(c->volumetric_mean_radius) * 600000;       // Nuclei are porous ice: about six tenths the density of water.
    c->absolute_magnitude = c->H1 ? c->H1 : h_nucleus;
    c->BV_color = 0.65;                                             // Sunlight, near enough: a coma is dust and gas scattering it back at us.

    append_cel(c);
    if (delete_buffer) delete[] buffer;
    return true;
}

int CatalogReader::read_comets_catalog(CelestialObject **cels, int max)
{
    std::string path = "catalogs" _FILESLASH "comets" _FILESLASH "comets.dat";
    char buffer[1024];
    char field[64];
    int num_read = 0, offset;
    CometRow row;

    // The four that get a cels[] slot without being asked for: the one everybody can name, and
    // the three great comets of living memory. Keyed on the IAU code because the discoverers'
    // names are not unique -- "McNaught" alone would match sixty-odd comets, nearly all of them
    // faint short-period ones, and not the Great Comet of 2007 that is meant here.
    static const char *default_comets[] = { "1P", "C/1995 O1", "C/1996 B2", "C/2006 P1", nullptr };

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1))
    {
        fclose(fp);
        return 0;
    }

    while (fgets(buffer, 1020, fp))
    {
        row.cel = nullptr;

        read_field_onebased(buffer, 18, 29, field);
        row.code = trim(field);
        read_field_onebased(buffer, 39, 66, field);
        row.name = comet_display_name(row.code, trim(field));

        read_field_onebased(buffer, 343, 365, field);
        row.T_peri = atof(field);
        read_field_onebased(buffer, 367, 389, field);
        row.q = atof(field);
        read_field_onebased(buffer, 391, 413, field);
        row.e = atof(field);
        read_field_onebased(buffer, 463, 485, field);
        row.incl = atof(field);

        if (!row.code.size() && !row.name.size()) continue;

        bool wanted = false;
        for (int k=0; default_comets[k]; k++) if (row.code == default_comets[k]) wanted = true;

        if (wanted)
        {
            load_comet(&row, buffer);
            num_read++;
            offset++;
            if (offset >= (max-1))
            {
                comets.push_back(row);
                fclose(fp);
                return num_read;
            }
        }

        comets.push_back(row);
    }

    fclose(fp);
    return num_read;
}

static double accepted_exoplanet_inclination(double inclination)
{
    return std::isfinite(inclination) && inclination >= 2 * fiftyseventh ? inclination : 0;
}

static bool hot_jupiter_inclination_exemption(const Planet* planet)
{
    if (!planet || !planet->orbit) return false;
    // The general classifier also labels short-period sub-Neptunes as hot
    // Jupiters. Reserve this exemption for giant masses or giant radii.
    const bool giant = planet->mass >= 0.2 * jupiter_mass ||
        planet->volumetric_mean_radius >= 0.6 * jupiter_radius;
    return giant && (planet->type == hot_jupiter ||
        (planet->orbit->period > 0 && planet->orbit->period < 10 * oneday));
}

static bool broad_exoplanet_inclination(const Planet* planet)
{
    return planet && std::isfinite(planet->inclination_error_upper) &&
        std::isfinite(planet->inclination_error_lower) &&
        fabs(planet->inclination_error_upper) >= 20 * fiftyseventh &&
        fabs(planet->inclination_error_lower) >= 20 * fiftyseventh;
}

static void refresh_planet_mass_model(Planet& planet)
{
    if (planet.radius_evidence == PlanetMeasurement::estimated && !planet.radius_estimate_supplied)
        planet.estimate_radius();
    planet.classify();
    if (!planet.environment_pending) planet.apply_cosmic_shoreline();
}

void CatalogReader::reconcile_exoplanet_inclinations(
    Star* host_star,
    const std::vector<Planet*>& planets,
    std::vector<double>& pincls,
    std::vector<double>& pnodes)
{
    const size_t n = planets.size();
    if (n == 0 || pincls.size() != n || pnodes.size() != n) return;
    for (size_t i = 0; i < n; ++i)
    {
        pincls[i] = accepted_exoplanet_inclination(pincls[i]);
        // An exact edge-on catalog value is a placeholder without transit evidence.
        if (pincls[i] == 90 * fiftyseventh && (!planets[i] || !planets[i]->transiting)) pincls[i] = 0;
    }

    const bool has_confirmed = std::any_of(planets.begin(), planets.end(), [](const Planet* planet)
    {
        return planet && !planet->catalog_candidate;
    });
    std::vector<double> precise, available, transiting;
    for (size_t i = 0; i < n; ++i)
    {
        if (pincls[i] == 0) continue;
        if (has_confirmed && planets[i] && planets[i]->catalog_candidate) continue;
        available.push_back(pincls[i]);
        const Planet* planet = planets[i];
        if (planet && planet->transiting) transiting.push_back(pincls[i]);
        if (!planet || broad_exoplanet_inclination(planet) ||
            hot_jupiter_inclination_exemption(planet)) continue;
        const bool published_errors = std::isfinite(planet->inclination_error_upper) &&
            std::isfinite(planet->inclination_error_lower);
        // Non-placeholder near-edge-on measurements remain useful reference candidates.
        // This does not classify them as transiting; that status comes from source metadata.
        const bool edge_on_reference = pincls[i] >= 80 * fiftyseventh && pincls[i] <= 100 * fiftyseventh;
        if (published_errors || edge_on_reference) precise.push_back(pincls[i]);
    }
    const auto reference = [](std::vector<double> values)
    {
        double transit_sum = 0;
        size_t transit_count = 0;
        for (double inclination : values)
        {
            if (inclination >= 80 * fiftyseventh && inclination <= 100 * fiftyseventh)
            {
                transit_sum += inclination;
                ++transit_count;
            }
        }
        if (transit_count) return transit_sum / transit_count;
        // Preserve the dominant four-degree cluster, including supplementary
        // representations of the same orbital plane.
        double cluster_reference = 0;
        size_t anchor_votes = 0;
        for (double candidate : values)
        {
            size_t votes = 0, direct_votes = 0;
            double sum = 0;
            for (double inclination : values)
            {
                if (fabs(candidate - inclination) < 4 * fiftyseventh)
                {
                    ++votes;
                    ++direct_votes;
                    sum += inclination;
                }
                else if (fabs((_pi - candidate) - inclination) < 4 * fiftyseventh)
                {
                    ++votes;
                    sum += _pi - inclination;
                }
            }
            if (votes > anchor_votes || (votes == anchor_votes && direct_votes > anchor_votes / 2))
            {
                anchor_votes = votes;
                cluster_reference = sum / votes;
            }
        }
        if (cluster_reference) return cluster_reference;
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    };
    const double precise_reference = reference(precise);
    double anchor = reference(transiting);
    if (!anchor && host_star && host_star->has_disk) anchor = host_star->disk_heliocen_inclination;
    if (!anchor) anchor = precise_reference;
    if (!anchor) anchor = reference(available);
    if (!anchor && host_star) anchor = host_star->rot_heliocen_incl;
    if (host_star) host_star->planets_heliocen_inclination = anchor;
    if (!anchor) return;

    for (size_t i = 0; i < n; ++i)
    {
        Planet* planet = planets[i];
        bool replace = pincls[i] == 0;
        if (!replace && precise_reference && planet && !planet->catalog_candidate && broad_exoplanet_inclination(planet) &&
            !hot_jupiter_inclination_exemption(planet))
        {
            const double lower = pincls[i] - fabs(planet->inclination_error_lower);
            const double upper = pincls[i] + fabs(planet->inclination_error_upper);
            // Broad estimates remain useful until a more precise planet-plane
            // estimate falls outside their published uncertainty interval.
            replace = precise_reference < lower || precise_reference > upper;
        }
        if (!replace) continue;
        const double replacement = pincls[i] == 0 ? anchor : precise_reference;
        const double new_sin = sin(replacement);
        bool mass_changed = false;
        if (planet && new_sin > 0.05 && planet->msini > 0 && planet->mass_evidence != PlanetMeasurement::observed)
        {
            const double mass = planet->msini / new_sin;
            mass_changed = mass != planet->mass;
            planet->mass = mass;
            planet->mass_evidence = mass > planet->msini * 1.000001
                ? PlanetMeasurement::estimated : PlanetMeasurement::minimum;
        }
        pincls[i] = replacement;
        if (planet && planet->orbit) planet->orbit->inclination = replacement;
        if (mass_changed) refresh_planet_mass_model(*planet);
    }
}

#define _debug_exoplanet_inclinations 0
static void set_transit_phase(Planet& planet)
{
    Orbit& orbit = *planet.orbit;
    const double e = orbit.eccentricity;
    if (!orbit.epoch_is_transit || !(orbit.period > 0) || !(orbit.semimajor_axis > 0)
        || e < 0 || e >= 1) return;

    auto* host = static_cast<Star*>(orbit.center);
    const double date = J2000_TIME_T + (orbit.epoch - J2000) * oneday;
    host->update_location(date);
    auto displacement = cels[0]->location - host->location;
    const Point to_observer(displacement);
    const auto set_anomaly = [&](double true_anomaly)
    {
        const double eccentric_anomaly = atan2(sqrt(1 - e * e) * sin(true_anomaly), e + cos(true_anomaly));
        orbit.mean_anomaly = eccentric_anomaly - e * sin(eccentric_anomaly);
    };
    const auto projection = [&](double true_anomaly)
    {
        set_anomaly(true_anomaly);
        planet.update_location(date);
        Point direction = planet.location.local_position - host->location.local_position;
        direction.scale(1);
        return direction.x * to_observer.x + direction.y * to_observer.y + direction.z * to_observer.z;
    };
    // Project the observer's direction into the final orbital plane, selecting inferior conjunction.
    const double along_periapsis = projection(0);
    const double along_quadrature = projection(half_pi);
    set_anomaly(atan2(along_quadrature, along_periapsis));
    host->update_location(simnow);
}

static Point stellar_sightline(const Star& star)
{
    const auto& location = star.location;
    const auto& sun = cels[0]->location;
    return (location.galactic_center - sun.galactic_center) * (1e6 * light_year)
        + (location.system_center - sun.system_center) + (location.local_position - sun.local_position);
}

static int stellar_exoname_hd(const std::string& designation)
{
    if (designation.size() <= 2 || designation.compare(0, 2, "HD") != 0 ||
        designation.find_first_not_of("0123456789 ", 2) != std::string::npos) return 0;
    const long number = std::strtol(designation.c_str() + 2, nullptr, 10);
    return number > 0 && number <= std::numeric_limits<int>::max() ? static_cast<int>(number) : 0;
}

static void apply_stellar_exoname(int hd, const std::string& name, const ExactStarSearchIndex* lookup = nullptr)
{
    if (name.empty()) return;
    Star* star = hdcache && hd <= MAX_HD ? hdcache[hd] : nullptr;
    if (!star)
    {
        const std::string designation = "HD " + std::to_string(hd);
        const int index = find_object(designation.c_str(), true, 9e29, 1, lookup);
        if (index >= 0 && cels[index]->typeclass() == class_star) star = static_cast<Star*>(cels[index]);
    }
    if (star && !star->deleted) star->local_name = name;
}

void CatalogReader::read_stellar_exonames()
{
    const alienorum::CatalogLock lock(catalog_mutex);
    std::ifstream input("exoname.dat");
    for (std::string line; std::getline(input, line);)
    {
        if (line.size() <= 40 || line.compare(0, 2, "HD") != 0) continue;
        const int hd = stellar_exoname_hd(trim(line.substr(0, 39)));
        if (hd > 0) apply_stellar_exoname(hd, trim(line.substr(40, 23)));
    }
}

void CatalogReader::apply_exoplanet_names(const std::map<int, std::vector<int>>& planet_celids,
    const ExactStarSearchIndex *lookup)
{
    alienorum::CatalogLock catalog_lock(catalog_mutex);
    std::unique_ptr<ExactStarSearchIndex> local_lookup;
    if (!lookup)
    {
        local_lookup = std::make_unique<ExactStarSearchIndex>();
        lookup = local_lookup.get();
    }
    std::map<std::string, std::string> planet_names;
    std::map<std::string, std::string> planet_types;
    std::map<std::string, double> planet_temps;
    std::map<std::string, double> planet_incls;
    std::map<std::string, double> planet_nodes;
    std::map<std::string, double> planet_istars;
    std::map<std::string, double> planet_bvcols;
    std::map<std::string, double> planet_albedines;
    std::map<std::string, bool> planet_name_used;
    bool any_planet_name_used = false;
    struct PlanetDisplayIdentity
    {
        double period;
        std::string letter, name;
    };
    std::map<int, std::vector<PlanetDisplayIdentity>> display_identities;

    FILE *fp;
    char buffer[2048];
    fp = fopen("exoname.dat", "r");
    if (fp)
    {
        char field[256];
        while (fgets(buffer, 2046, fp))
        {
            if (strncmp(buffer, "#@planet ", 9) == 0)
            {
                const std::string record = trim(buffer + 9);
                std::string fields[4];
                if (record.find('|') != std::string::npos)
                {
                    std::istringstream columns(record);
                    for (auto& field : fields)
                    {
                        std::getline(columns, field, '|');
                        field = trim(field);
                    }
                }
                else
                {
                    const auto boundary = record.find("  ");
                    if (boundary == std::string::npos) continue;
                    fields[0] = record.substr(0, boundary);
                    std::istringstream columns(record.substr(boundary));
                    columns >> fields[1] >> fields[2];
                    std::getline(columns, fields[3]);
                    fields[3] = trim(fields[3]);
                }
                double period = 0;
                if (!parse_numeric_value(fields[1], period) || period <= 0 || fields[2].size() != 1
                    || fields[2][0] < 'b' || fields[2][0] > 'z') continue;
                const int host = find_object(fields[0].c_str(), true, 9e29, 1, lookup);
                if (host >= 0) display_identities[host].push_back({period, fields[2], fields[3]});
                continue;
            }
            if (buffer[0] == '#') continue;
            if (strlen(buffer) < 40) continue;

            read_field_onebased(buffer, 1, 39, field);
            std::string designation = trim(field);

            read_field_onebased(buffer, 41, 63, field);
            std::string friendly = trim(field);

            const int hd = stellar_exoname_hd(designation);
            if (hd > 0)
            {
                apply_stellar_exoname(hd, friendly, lookup);
                continue;
            }

            planet_names[designation] = friendly;
            planet_name_used[designation] = false;

            if (strlen(buffer) < 65) continue;
            read_field_onebased(buffer, 65, 87, field);
            std::string ptype = trim(field);
            if (ptype.size()) planet_types[designation] = ptype;

            if (strlen(buffer) < 89) continue;
            read_field_onebased(buffer, 89, 103, field);
            double T = atof(field);
            if (T) planet_temps[designation] = T;

            if (strlen(buffer) < 105) continue;
            read_field_onebased(buffer, 105, 115, field);
            double i = atof(field);
            if (i) planet_incls[designation] = i;

            if (strlen(buffer) < 117) continue;
            read_field_onebased(buffer, 117, 128, field);
            double n = atof(field);
            if (n) planet_nodes[designation] = n;

            if (strlen(buffer) < 129) continue;
            read_field_onebased(buffer, 129, 143, field);
            double l = atof(field);
            if (l) planet_istars[designation] = l;

            if (strlen(buffer) < 145) continue;
            read_field_onebased(buffer, 145, 155, field);
            std::string bvstr = trim(field);
            double bv = atof(field);
            if      (!strcmp(bvstr.c_str(), "red"       )) bv =  1.5;
            else if (!strcmp(bvstr.c_str(), "reddish"   )) bv =  1.0;
            else if (!strcmp(bvstr.c_str(), "gray"      )) bv =  0.6;
            else if (!strcmp(bvstr.c_str(), "bluish"    )) bv =  0.3;
            else if (!strcmp(bvstr.c_str(), "blue"      )) bv = -0.1;
            if (bv) planet_bvcols[designation] = bv;

            if (strlen(buffer) < 157) continue;
            read_field_onebased(buffer, 157, 177, field);
            double alb = atof(field);
            if (alb) planet_albedines[designation] = alb;
        }

        fclose(fp);
    }

    const auto designation_key = [](const std::string& designation)
    {
        std::string key;
        for (unsigned char c : designation)
        {
            if (!std::isspace(c)) key += c;
        }
        // An omitted primary component and an explicit A describe the same host.
        // Preserve B and later components so planets around different stars stay distinct.
        if (key.size() > 2 && key[key.size() - 2] == 'A'
            && key.back() >= 'b' && key.back() <= 'z')
        {
            key.erase(key.size() - 2, 1);
        }
        for (char& c : key) c = std::tolower(static_cast<unsigned char>(c));
        return key;
    };

    std::unordered_map<std::string, std::string> normalized_planet_names;
    for (const auto& entry : planet_names)
    {
        normalized_planet_names.emplace(designation_key(entry.first), entry.first);
    }

    for (auto const& [idx, row] : planet_celids)
    {
        Star *s = (Star*)cels[idx];
        if (s->orbit) s->update_location(simnow);
        const Point sightline = stellar_sightline(*s);
        const auto is_confirmed = [](int id) { return !static_cast<Planet*>(cels[id])->catalog_candidate; };
        const bool has_confirmed = std::any_of(row.begin(), row.end(), is_confirmed);

        double sysincl = 0, sysnode = 0;
        double stincl = s->rot_heliocen_incl ? s->rot_heliocen_incl : s->obliquity;
        double stnode = s->rot_heliocen_node ? s->rot_heliocen_node : s->equinox;
        if (s->has_disk)
        {
            sysincl = s->disk_heliocen_inclination;
            sysnode = s->disk_heliocen_node;
        }
        double transit_node_sin = 0, transit_node_cos = 0;
        bool have_transit_node = false;
        for (const int planet_id : row)
        {
            const Planet* planet = static_cast<Planet*>(cels[planet_id]);
            if ((has_confirmed && !is_confirmed(planet_id)) || !planet->transiting || !planet->orbit
                || planet->orbit->heliocentric_node_assumed || !planet->orbit->heliocentric_node) continue;
            transit_node_sin += sin(planet->orbit->heliocentric_node);
            transit_node_cos += cos(planet->orbit->heliocentric_node);
            have_transit_node = true;
        }
        if (have_transit_node)
        {
            sysnode = atan2(transit_node_sin, transit_node_cos);
            if (sysnode < 0) sysnode += 2 * _pi;
        }
        std::vector<double> pincls, pnodes;
        std::vector<double> cincls, cnodes;

        int i, n = row.size();
        for (i = 0; i < n; i++)
        {
            Planet *p = (Planet*)cels[row[i]];
            std::string designation = p->catalog_designation.empty() ? p->name : p->catalog_designation;
            if (p->catalog_designation.empty()) p->catalog_designation = designation;
            p->origname = designation;

            if (planet_names.find(designation) == planet_names.end())
            {
                std::vector<std::string> candidate_desigs;
                candidate_desigs.push_back(designation);

                if (designation.size() > 2)
                {
                    char p_let = designation.back();
                    if (p_let >= 'b' && p_let <= 'z')
                    {
                        size_t dlen = designation.size();
                        if (dlen >= 3 && designation[dlen - 2] == 'A')
                        {
                            candidate_desigs.push_back(designation.substr(0, dlen - 2) + p_let);
                        }
                        if (dlen >= 4 && designation[dlen - 2] == 'A' && designation[dlen - 3] == ' ')
                        {
                            candidate_desigs.push_back(designation.substr(0, dlen - 3) + " " + p_let);
                        }
                    }
                }

                if (s)
                {
                    char p_let = designation.empty() ? 'b' : designation.back();
                    if (p_let >= 'b' && p_let <= 'z')
                    {
                        for (const std::string& alias : {std::string(s->name), s->origname,
                            std::string(s->Bayer), std::string(s->Flamsteed)})
                        {
                            if (!alias.empty()) candidate_desigs.push_back(alias + " " + p_let);
                        }
                        for (const auto& alias : s->catalog_aliases) candidate_desigs.push_back(alias + " " + p_let);
                        if (s->Gliese[0])
                        {
                            candidate_desigs.push_back(std::string(s->Gliese) + " " + p_let);
                            candidate_desigs.push_back(std::string(s->Gliese) + "  " + p_let);
                        }

                        if (s->HD)
                        {
                            candidate_desigs.push_back("HD " + std::to_string(s->HD) + " " + p_let);
                        }
                        if (s->HIP)
                        {
                            candidate_desigs.push_back("HIP " + std::to_string(s->HIP) + " " + p_let);
                        }
                    }
                }

                bool found = false;
                for (const auto& cdesig : candidate_desigs)
                {
                    if (planet_names.find(cdesig) != planet_names.end())
                    {
                        designation = cdesig;
                        found = true;
                        break;
                    }
                    const auto normalized = normalized_planet_names.find(designation_key(cdesig));
                    if (normalized != normalized_planet_names.end())
                    {
                        designation = normalized->second;
                        found = true;
                    }
                    if (found)
                    {
                        break;
                    }
                }
            }

            if (planet_incls.find(designation) != planet_incls.end())
                pincls.push_back(planet_incls[designation] * fiftyseventh);
            else if (p->orbit && !p->orbit->heliocentric_inclination_assumed)
            {
                pincls.push_back((p->orbit->heliocentric_inclination || p->orbit->heliocentric_node)
                    ? p->orbit->heliocentric_inclination : p->orbit->inclination);
            }
            else pincls.push_back(0);

            double p_node = p->orbit && !p->orbit->heliocentric_node_assumed ? p->orbit->heliocentric_node : 0;
            if (planet_nodes.find(designation) != planet_nodes.end())
                p_node = planet_nodes[designation] * fiftyseventh;
            pnodes.push_back(p_node);

            if (planet_names.find(designation) != planet_names.end())
            {
                strcpy(p->name, planet_names[designation].c_str());
                p->namelen = 0;
                planet_name_used[designation] = true;
                any_planet_name_used = true;
            }

            const PlanetDisplayIdentity *identity = nullptr;
            for (const auto &entry : display_identities[s->seqno])
            {
                if (!p->orbit || fabs(p->orbit->period / oneday - entry.period) > 0.05 * entry.period) continue;
                if (identity)
                {
                    identity = nullptr;
                    break;
                }
                identity = &entry;
            }
            if (identity)
            {
                p->display_designation = std::string(s->name) + " " + identity->letter;
                const std::string display = identity->name.empty() ? p->display_designation : identity->name;
                snprintf(p->name, sizeof(p->name), "%s", display.c_str());
                p->namelen = 0;
            }
            else if (p->catalog_designation.size() > 2 && p->catalog_designation.back() >= 'b' &&
                p->catalog_designation.back() <= 'z' &&
                !std::islower(static_cast<unsigned char>(p->catalog_designation[p->catalog_designation.size() - 2])))
            {
                p->display_designation = std::string(s->name) + " " + p->catalog_designation.back();
                if (planet_names.find(designation) == planet_names.end())
                {
                    snprintf(p->name, sizeof(p->name), "%s", p->display_designation.c_str());
                    p->namelen = 0;
                }
            }

            if (planet_types.find(designation) != planet_types.end())
            {
                const char* ihavetomove = planet_types[designation].c_str();
                if (!strcmp(ihavetomove, "gas_giant")) p->type = gas_giant;
                else if (!strcmp(ihavetomove, "hot_jupiter")) p->type = hot_jupiter;
                else if (!strcmp(ihavetomove, "rocky")) p->type = rocky;
                else if (!strcmp(ihavetomove, "super_venus"))
                {
                    p->type = rocky;
                    if (!p->volumetric_mean_radius) p->estimate_radius();
                    double pressure = 100.0 * oneatm * p->estimate_surface_gravity();
                    if (std::isfinite(pressure))
                    {
                        auto* air = p->ensure_atmosphere();
                        air->surface_pressure = pressure;
                        // This catalog scenario sets its own pressure before first display.
                        if (p->environment_pending) air->pressure_model["lock_pressure"] = true;
                    }
                }
                else if (!strcmp(ihavetomove, "lavaworld")) p->type = lavaworld;
                else if (!strcmp(ihavetomove, "ice_giant")) p->type = ice_giant;
                else if (!strcmp(ihavetomove, "icy")) p->type = icy;
                else if (!strcmp(ihavetomove, "hycean")) p->type = hycean;
                else if (!strcmp(ihavetomove, "waterworld")) p->type = waterworld;
                p->lock_type = true;
                p->set_color_from_type(p->is_in_con_HZ());
            }

            if (planet_temps.find(designation) != planet_temps.end()) p->temperature = planet_temps[designation];
            if (planet_bvcols.find(designation) != planet_bvcols.end())
            {
                p->BV_color = planet_bvcols[designation];
                p->lock_bv_color = true;
                p->is_bv_observed = true;
            }
            if (planet_albedines.find(designation) != planet_albedines.end())
            {
                p->albedo = planet_albedines[designation];
                if (!p->volumetric_mean_radius) p->estimate_radius();
                p->estimate_albedo_and_absmagn();
                p->set_color_from_type(p->is_in_con_HZ());
            }
        }

        bool have_companion_plane = false;
        double companion_node = 0;
        for (double& inclination : pincls)
        {
            inclination = accepted_exoplanet_inclination(inclination);
        }
        const auto supplied_inclinations = pincls;
        const auto supplied_nodes = pnodes;
        if (s->multisys)
        {
            for (char c = 'A'; c <= 'Z'; c++)
            {
                Star *comp = s->multisys->get_member(c);
                if (comp && comp->orbit && comp->orbit->center == s)
                {
                    cincls.push_back(comp->orbit->heliocentric_inclination);
                    cnodes.push_back(comp->orbit->heliocentric_node);
                    if (!have_companion_plane && (cincls.back() || cnodes.back()))
                    {
                        companion_node = cnodes.back();
                        have_companion_plane = true;
                    }
                }
            }
        }

#if _debug_exoplanet_inclinations
        std::cout << s->name;
        if (s->HD) std::cout << " HD " << s->HD;
        std::cout << std::endl;

        std::cout << "System: " << (sysincl*fiftyseven) << "," << (sysnode*fiftyseven) << std::endl;
        std::cout << "Star:   " << (stincl*fiftyseven) << "," << (stnode*fiftyseven) << std::endl;
#endif

        std::vector<Planet*> sys_planets;
        std::vector<double> classified_masses;
        for (i = 0; i < (int)row.size(); i++)
        {
            sys_planets.push_back((Planet*)cels[row[i]]);
            classified_masses.push_back(cels[row[i]]->mass);
        }
        reconcile_exoplanet_inclinations(s, sys_planets, pincls, pnodes);
        if (s->planets_heliocen_inclination) sysincl = s->planets_heliocen_inclination;

        // A host that is itself a stellar companion can use its own binary orbit.
        if (!have_companion_plane && s->orbit && s->orbit->center &&
            s->orbit->center->typeclass() == class_star &&
            (s->orbit->heliocentric_inclination || s->orbit->heliocentric_node))
        {
            companion_node = s->orbit->heliocentric_node;
            have_companion_plane = true;
        }

        n = pincls.size();
        int l=0;
        double m=0;
        double pmeanincl=0, pmeannode=0;
        for (i=0; i<n; i++)
        {
            if (has_confirmed && !is_confirmed(row[i])) continue;
            double sini = 1;
            if (pincls[i])
            {
                sini = sin(pincls[i]);
                pmeanincl += pincls[i];
                l++;
            }
            if (pnodes[i])
            {
                // TODO: Account for retrograde nodes e.g. 30deg is coplanar with 210deg.
                double node = pnodes[i];
                double mnew = m+sini;
                if (m)
                {
                    // Account for nodes near 0 and 360 deg.
                    if (node > _pi && pmeannode < _pi) node -= _pi*2;
                    else if (node < _pi && pmeannode > _pi) node += _pi*2;
                }
                pmeannode = (m ? (pmeannode * (double)m/mnew) : pmeannode) + node * sini / mnew;
                m = mnew;
            }
#if _debug_exoplanet_inclinations
            std::cout << "Planet: " << (pincls[i]*fiftyseven) << "," << (pnodes[i]*fiftyseven) << std::endl;
#endif
        }

        if (l) pmeanincl /= l;
        if (pmeannode < 0) pmeannode += _pi*2;

        n = cincls.size();
        double cmeanincl=0, cmeannode=0;
        l=m=0;
        for (i=0; i<n; i++)
        {
            double sini = 1;
            if (cincls[i])
            {
                sini = sin(cincls[i]);
                cmeanincl += cincls[i];
                l++;
            }
            if (cnodes[i])
            {
                double node = cnodes[i];
                double mnew = m+sini;
                if (m)
                {
                    if (node > _pi && cmeannode < _pi) node -= _pi*2;
                    else if (node < _pi && cmeannode > _pi) node += _pi*2;
                }
                cmeannode = (m ? (cmeannode * (double)m/mnew) : cmeannode) + node * sini / mnew;
                m = mnew;
            }
#if _debug_exoplanet_inclinations
            std::cout << "Comp:   " << (cincls[i]*fiftyseven) << "," << (cnodes[i]*fiftyseven) << std::endl;
#endif
        }

        if (l) cmeanincl /= l;

#if _debug_exoplanet_inclinations
        std::cout << std::endl;
#endif

        // planets > system > star > comps
        if (s->planets_heliocen_inclination && !sysincl)
        {
            sysincl = s->planets_heliocen_inclination;
        }
        if (pmeanincl && !sysincl)
        {
            sysincl = pmeanincl;
        }
        if (!sysincl && stincl)
        {
            sysincl = stincl;
        }
        if (cmeanincl && !sysincl)
        {
            sysincl = cmeanincl;
        }
        if (!sysincl && s->orbit && s->orbit->heliocentric_inclination)
        {
            sysincl = s->orbit->heliocentric_inclination;
        }
        if (sysincl)
        {
            if (!stincl) stincl = sysincl;
            n = pincls.size();
            for (i=0; i<n; i++) if (!pincls[i]) pincls[i] = sysincl;
            n = cincls.size();
            for (i=0; i<n; i++) if (!cincls[i]) cincls[i] = sysincl;
        }

        if (pmeannode && !sysnode) sysnode = pmeannode;
        if (!sysnode && stnode) sysnode = stnode;
        if (cmeannode && !sysnode) sysnode = cmeannode;
        if (have_companion_plane && !sysnode) sysnode = companion_node;
        if (!sysnode && s->orbit && s->orbit->heliocentric_node) sysnode = s->orbit->heliocentric_node;
        if (!stnode && sysnode)
        {
            stnode = sysnode;
        }
        n = pnodes.size();
        for (i = 0; i < n; i++)
        {
            if (!pnodes[i])
            {
                const auto* planet = static_cast<const Planet*>(cels[row[i]]);
                const double angle = planet->orbit->host_spin_orbit_angle;
                if (s->lock_equatorial_plane && s->stellar_rotation.is_object()
                    && s->stellar_rotation.value("inclination_supplied", false)
                    && std::isfinite(angle) && angle >= 0 && angle <= _pi)
                {
                    const double spin_inclination = s->rot_heliocen_incl;
                    const double denominator = sin(spin_inclination) * sin(pincls[i]);
                    if (denominator > 1e-8)
                    {
                        // True spin–orbit angles constrain the magnitude of the relative node.
                        // Adopt the positive branch when the projected direction is unavailable.
                        const double cosine = (cos(angle) - cos(spin_inclination) * cos(pincls[i])) / denominator;
                        if (std::abs(cosine) <= 1.0 + 1e-8)
                        {
                            pnodes[i] = fmod(s->rot_heliocen_node + acos(std::clamp(cosine, -1.0, 1.0)) + 2 * _pi, 2 * _pi);
                            continue;
                        }
                    }
                }
                double direct_delta = fabs(pincls[i] - sysincl);
                double fold_delta = fabs((_pi - pincls[i]) - sysincl);
                if (fold_delta < direct_delta)
                {
                    pnodes[i] = fmod(sysnode + _pi, 2.0 * _pi);
                }
                else
                {
                    pnodes[i] = sysnode;
                }
            }
        }
        n = cnodes.size();
        for (i = 0; i < n; i++)
        {
            if (!cnodes[i])
            {
                cnodes[i] = sysnode;
            }
        }

#if _debug_exoplanet_inclinations
        std::cout << "Filled in:" << std::endl;
        std::cout << "System: " << (sysincl*fiftyseven) << "," << (sysnode*fiftyseven) << std::endl;
        std::cout << "Star:   " << (stincl*fiftyseven ) << "," << (stnode*fiftyseven ) << std::endl;

        n = pincls.size();
        for (i=0; i<n; i++) std::cout << "Planet: " << (pincls[i]*fiftyseven) << "," << (pnodes[i]*fiftyseven) << std::endl;
        n = cincls.size();
        for (i=0; i<n; i++) std::cout << "Comp:   " << (cincls[i]*fiftyseven) << "," << (cnodes[i]*fiftyseven) << std::endl;

        std::cout << std::endl;
#endif

        if (sysincl) s->planets_heliocen_inclination = sysincl;
        if (sysnode) s->planets_heliocen_node = sysnode;

        s->location.local_system_plane = system_plane_from_incl_and_node((fabs(sysincl) >= 1e-6) ? sysincl : half_pi,
                                         sysnode, sightline);
        s->lock_system_plane = true;

#if _debug_exoplanet_inclinations
        double czincl, cznode;
        incl_and_node_from_system_plane(s->location.local_system_plane, czincl, cznode, s->location.system_center);
        std::cout << "Double check: " << (czincl*fiftyseven) << "," << (cznode*fiftyseven) << std::endl;
#endif

        n = row.size();
        for (i=0; i<n; i++)
        {
            Planet *p = (Planet*)cels[row[i]];
            if (planet_istars.find(p->origname) != planet_istars.end())
            {
                stnode = pnodes[i] - planet_istars[p->origname]*fiftyseventh;
#if _debug_exoplanet_inclinations
                std::cout << "Star:   " << (stincl*fiftyseven ) << "," << (stnode*fiftyseven ) << std::endl;
#endif
            }

            // Preserve the source frame for subsequent catalog passes and serialization.
            const double projected = sin(pincls[i]);
            if (p->msini > 0 && projected > 0.05 && p->mass_evidence != PlanetMeasurement::observed)
                p->mass = p->msini / projected;
            const double sky_inclination = pincls[i] ? pincls[i] : half_pi;
            p->orbit->heliocentric_inclination = sky_inclination;
            p->orbit->heliocentric_node = pnodes[i];
            p->orbit->heliocentric_inclination_assumed = supplied_inclinations[i] == 0 || sky_inclination != supplied_inclinations[i];
            p->orbit->heliocentric_node_assumed = supplied_nodes[i] == 0;
            elements_in_new_reference_plane(system_plane_from_incl_and_node(sky_inclination, pnodes[i], sightline),
                                            s->location.local_system_plane,
                                            p->orbit->inclination, p->orbit->ascending_node);

            p->location.local_system_plane = s->location.local_system_plane;
            if (p->orbit->epoch_is_transit)
            {
                set_transit_phase(*p);
                p->update_location(simnow);
            }
            p->lock_equatorial_plane = false;
            if (p->mass != classified_masses[i])
            {
                p->mass_evidence = p->mass > p->msini * 1.000001
                    ? PlanetMeasurement::estimated : PlanetMeasurement::minimum;
                refresh_planet_mass_model(*p);
            }

#if _debug_exoplanet_inclinations
            p->update_location(simnow);
            double czincl, cznode;
            incl_and_node_from_system_plane(p->location.orbital_plane, czincl, cznode, s->location.system_center);
            std::cout << "Double check " << p->name << ": " << (czincl*fiftyseven) << "," << (cznode*fiftyseven) << std::endl;
#endif

            p->origname = p->name;
        }

        elements_in_new_reference_plane(system_plane_from_incl_and_node((fabs(sysincl) >= 1e-6) ? stincl : half_pi,
                                        stnode,
                                        sightline),
                                        s->location.local_system_plane,
                                        s->obliquity, s->equinox);

        if (s->multisys)
        {
            i = 0;
            n = cincls.size();
            for (char c = 'A'; c <= 'Z'; c++)
            {
                Star *comp = s->multisys->get_member(c);
                if (comp && comp->orbit && comp->orbit->center == s)
                {
                    assert(i<n);
                    elements_in_new_reference_plane(system_plane_from_incl_and_node((fabs(sysincl) >= 1e-6) ? cincls[i] : half_pi,
                                                    cnodes[i],
                                                    sightline),
                                                    s->location.local_system_plane,
                                                    comp->orbit->inclination, comp->orbit->ascending_node);

                    comp->location.local_system_plane = s->location.local_system_plane;

#if _debug_exoplanet_inclinations
                    comp->update_location(simnow);
                    double czincl, cznode;
                    incl_and_node_from_system_plane(comp->location.orbital_plane, czincl, cznode, comp->location.system_center);
                    std::cout << "Double check " << comp->name << ": " << (czincl*fiftyseven) << "," << (cznode*fiftyseven) << std::endl;
#endif
                    i++;
                }
            }
        }

#if _debug_exoplanet_inclinations
        std::cout << std::endl << std::endl;
#endif
    }

    if (any_planet_name_used) for (auto& [designation, name] : planet_names)            // This line gets hit twice, once with no matches and once with hopably all matched.
    {
        if (!planet_name_used[designation]) std::cerr << "WARNING - exoname not matched: " << designation << " / " << name << std::endl;
    }
}

bool CatalogReader::worth_searching(std::string star_name)
{
    if (!strcmp(star_name.substr(0, 5).c_str(), "2MASS")) return false;
    if (!strcmp(star_name.substr(0, 6).c_str(), "Kepler"))
        return false;
    if (!strcmp(star_name.substr(0, 5).c_str(), "CoRoT")) return false;
    if (!strcmp(star_name.substr(0, 5).c_str(), "Qatar")) return false;
    if (!strcmp(star_name.substr(0, 4).c_str(), "Gaia")) return false;
    if (!strcmp(star_name.substr(0, 4).c_str(), "Wolf")) return false;

    if (!strcmp(star_name.substr(0, 3).c_str(), "GJ ")) return true;
    if (((star_name.c_str()[0] >= 'A' && star_name.c_str()[0] <= 'Z')
            || (star_name.c_str()[0] >= 'a' && star_name.c_str()[0] <= 'z')
        )
            && star_name.c_str()[1] >= 'a' && star_name.c_str()[1] <= 'z'
            && star_name.c_str()[2] >= 'a' && star_name.c_str()[2] <= 'z'
       )
        return true;
    int l = star_name.size();
    if ((star_name.c_str()[0] >= '1' && star_name.c_str()[0] <= '9')
            && (star_name.c_str()[l-1] >= 'A' && star_name.c_str()[l-1] <= 'z')
       )
        return true;

    return false;
}

bool CatalogReader::is_82_eridani_alias(const std::string& name)
{
    const auto key = stellar_alias_key(name);
    return key == "82ERIDANI" || key == "82ERI" || key == "EERI" || key == "EERIDANI"
        || key == "HD20794" || key == "HIP15510" || key == "HR1008"
        || key == "GJ139" || key == "GL139" || key == "GLIESE139";
}

bool CatalogReader::is_82_eridani_host(const Star& star)
{
    if (star.HD == 20794 || star.HIP == 15510) return true;
    if (star.HD || star.HIP) return false;
    if (is_82_eridani_alias(star.name) || is_82_eridani_alias(star.Flamsteed)
        || is_82_eridani_alias(star.Gliese)) return true;
    return std::any_of(star.catalog_aliases.begin(), star.catalog_aliases.end(), is_82_eridani_alias);
}

int CatalogReader::confirmed_82_eridani_orbit(const Orbit& orbit)
{
    // Nari et al. 2025, A&A 693 A297. Catalog letters vary by provider and publication.
    constexpr double periods[] = {18.3142, 89.68, 647.6};
    constexpr double axes[] = {.1257, .3625, 1.3541};
    const bool has_period = std::isfinite(orbit.period) && orbit.period > 0;
    const double value = has_period ? orbit.period / oneday : orbit.semimajor_axis / AU;
    for (int index = 0; index < 3; ++index)
    {
        const double reference = has_period ? periods[index] : axes[index];
        if (std::abs(value - reference) <= .05 * reference) return index;
    }
    return -1;
}

int CatalogReader::read_exoplanets_catalog(CelestialObject **cels, int max)
{
    FILE *fp;
    char buffer[2048], wasfirst = 0;
    int offset, num_added = 0;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    std::string path = "catalogs" + _FSSTR;
    std::string startswith = "PSCompPars_";
    std::string candidate = "";
    std::vector<std::string> results;
    std::map<int, std::vector<int>> planet_celids;

    try
    {
        for (const auto& entry : fs::directory_iterator(path))
        {
            std::string entry_name = entry.path().filename().string();
            if (!fs::is_directory(entry.path())
                    &&
                    !strcmp(entry_name.substr(0, startswith.size()).c_str(), startswith.c_str())
               )
            {
                if (strcmp(entry_name.c_str(), candidate.c_str()) > 0) candidate = entry_name;
            }
        }
        if (!candidate.size()) return 0;
        std::cout << "Found " << candidate << std::endl;
        have_exo = true;
    }
    catch (const fs::filesystem_error& e)
    {
        std::cerr << "Error: " << e.what() << '\n';
        return 0;
    }

    path += candidate;
    ExoplanetRejections rejections;
    for (const auto& [source, provider] : std::array<std::pair<const char*, const char*>, 5>{{
        {"catalogs/exoplanet_rejections_nasa.json", "NASA"}, {"catalogs/exoplanet_rejections_eu.json", "EU"},
        {"catalogs/exoplanets.json", ""}, {"catalogs/exoplanets_nasa.json", "NASA"}, {"catalogs/exoplanets_eu.json", "EU"}}})
    {
        std::ifstream input(source);
        if (!input) continue;
        const auto rows = read_exoplanet_status_catalog(input, true);
        if (rows.is_array()) for (const auto& row : rows) rejections.add(row, provider);
    }
    rejections.resolve();

    std::stringstream lmss;
    lmss << "Loading exoplanets from " << path << "...";
    mtx.lock();
    loading_msg = lmss.str();
    mtx.unlock();

    fp = fopen(path.c_str(), "r");
    if (!fp) return 0;
    int i=0;
    int col_plnm=-1, col_stnm=-1, col_hd=-1, col_orbper=-1, col_sma=-1, col_rade=-1, col_radj=-1,
        col_mass_e=-1, col_mass_j=-1, col_eccn=-1, col_incl=-1, col_periepo=-1, col_argperi=-1,
        col_oblt=-1, col_sptp=-1, col_srad=-1, col_smass=-1, col_stemp=-1,
        col_ra=-1, col_decl=-1, col_dist=-1, col_vmag=-1, col_transit=-1;
    while (fgets(buffer, 2046, fp))
    {
        if (buffer[0] == '#' && buffer[2] == 'C' && buffer[3] == 'O'
                && buffer[4] == 'L' && buffer[5] == 'U' && buffer[6] == 'M'
                && buffer[7] == 'N'
           )
        {
            char *colon = strchr(buffer, ':');
            if (!colon) continue;
            *colon = 0;
            if (!strcmp(buffer, "# COLUMN pl_name")) col_plnm = i;
            if (!strcmp(buffer, "# COLUMN hostname")) col_stnm = i;
            if (!strcmp(buffer, "# COLUMN hd_name")) col_hd = i;
            if (!strcmp(buffer, "# COLUMN pl_orbper")) col_orbper = i;
            if (!strcmp(buffer, "# COLUMN pl_orbsmax")) col_sma = i;
            if (!strcmp(buffer, "# COLUMN pl_rade")) col_rade = i;
            if (!strcmp(buffer, "# COLUMN pl_radj")) col_radj = i;
            if (!strcmp(buffer, "# COLUMN pl_bmasse")) col_mass_e = i;
            if (!strcmp(buffer, "# COLUMN pl_bmassj")) col_mass_j = i;
            if (!strcmp(buffer, "# COLUMN pl_orbeccen")) col_eccn = i;
            if (!strcmp(buffer, "# COLUMN pl_orbincl")) col_incl = i;
            if (!strcmp(buffer, "# COLUMN tran_flag")) col_transit = i;
            if (!strcmp(buffer, "# COLUMN pl_orbtper")) col_periepo = i;
            if (!strcmp(buffer, "# COLUMN pl_orblper")) col_argperi = i;
            if (!strcmp(buffer, "# COLUMN pl_trueobliq")) col_oblt = i;
            if (!strcmp(buffer, "# COLUMN st_spectype")) col_sptp = i;
            if (!strcmp(buffer, "# COLUMN st_rad")) col_srad = i;
            if (!strcmp(buffer, "# COLUMN st_mass")) col_smass = i;
            if (!strcmp(buffer, "# COLUMN st_teff")) col_stemp = i;
            if (!strcmp(buffer, "# COLUMN ra")) col_ra = i;
            if (!strcmp(buffer, "# COLUMN dec")) col_decl = i;
            if (!strcmp(buffer, "# COLUMN sy_dist")) col_dist = i;
            if (!strcmp(buffer, "# COLUMN sy_vmag")) col_vmag = i;

            i++;
        }
        else if (wasfirst == '#' && buffer[0] != '#')
        {
            if (col_plnm<0 || col_stnm<0 || col_hd<0 || col_orbper<0 || col_sma<0
                    || (col_rade<0 && col_radj<0) || (col_mass_e<0 && col_mass_j<0)
                    || col_eccn<0 || col_incl<0 || col_periepo<0 || col_argperi<0
                    || col_oblt<0 || col_srad<0 || col_smass<0
                    || col_ra<0 || col_decl<0 || col_vmag<0
               )
            {
                std::stringstream oss;
                oss << "ERROR: Exoplanets file " << candidate << " missing one or more required columns!";
                mtx.lock();
                loading_msg = oss.str();
                mtx.unlock();
                std::cerr << loading_msg << std::endl;
                std::this_thread::sleep_for(std::chrono::milliseconds(60000));
                return 0;
            }
        }
        else if (buffer[0] != '#')
        {
            int j=-1, HD, HIP;
            Star *s = nullptr;
            bool s_is_new = false;
            searched = false;
            Planet *p = nullptr;
            char *comma, *field = buffer;
            std::string planet_name = "", star_name = "", spectral_type = "";
            double p_incl=0, star_radius=0, star_mass=0, star_ra=0, star_decl=0, star_dist=0, star_vmag = 1e29, star_temp=sun_temp;
            for (i=0; strlen(field); i++)
            {
                comma = strchr(field, ',');
                if (comma) *comma = 0;
                if (i == col_plnm)
                {
                    planet_name = field;
                    if (rejections.excludes({{"pl_name", planet_name}}))
                    {
                        delete p;
                        if (s_is_new) delete s;
                        p = nullptr;
                        s = nullptr;
                        break;
                    }
                    if (p)
                    {
                        strcpy(p->name, planet_name.c_str());
                    }
                }
                else if (i == col_stnm)
                {
                    star_name = field;
                }
                else if (i == col_hd)
                {
                    if (field[0] == 'H' && field[1] == 'D') field += 2;
                    HD = atoi(field);
                    HIP=0;
                    if (!HD && !strcmp(star_name.substr(0,2).c_str(), "HD")) HD = atoi(star_name.substr(2).c_str());
                    if (!strcmp(star_name.substr(0,3).c_str(), "HIP")) HIP = atoi(star_name.substr(3).c_str());

                    if (HD && hdcache[HD]) s = hdcache[HD];
                    else if (HIP && hipcache && hipcache[HIP]) s = hipcache[HIP];
                    else if (!HD && !HIP)
                    {
                        // In case of multi-planet system, scan the last several objects for an EXACT name match.
                        for (j=0; j<10; j++)
                        {
                            CelestialObject *cel = cels[ncelobjs-1-j];
                            // if (cel->typeclass() != class_star) continue;
                            if (cel->cenobj && !strcmp(cel->cenobj->name, star_name.c_str()))
                            {
                                s = (Star*)cel->cenobj;
                                break;
                            }
                        }

                        bool do_search = worth_searching(star_name);

                        if (!s && do_search)
                        {
                            searched = true;
                            j = find_object(star_name.c_str(), true);
                            if (j < 0)
                            {
                                std::cout << "Warning: failed to identify star " << star_name << "; adding from exoplanet catalog." << std::endl;
                                break;
                            }
                            if (cels[j]->typeclass() != class_star)
                            {
                                std::cerr << "ERROR: " << star_name << " matches " << cels[j]->name << " not a star." << std::endl;
                                break;
                            }
                            s = (Star*)cels[j];
                        }
                    }

                    if (!s)
                    {
                        s = new Star();
                        if (!s->has_custom_name) strcpy(s->name, star_name.c_str());
                        s->namelen = strlen(s->name);
                        s->cenobj = s;
                        s_is_new = true;
                    }

                    if (!p)
                    {
                        p = new Planet();
                        if (planet_name.size()) strcpy(p->name, planet_name.c_str());
                        p->namelen = strlen(p->name);
                    }
                    if (!p->orbit) p->orbit = new Orbit();
                    p->orbit->center = p->cenobj = s;
                    p->orbit->ascending_node = 0;           // unknown for exoplanets :(
                }
                else
                {
                    if (!s || !p)
                    {
                        std::cerr << "Columns out of sequence." << std::endl;
                        throw 0xbadda7a;
                    }
                    else if (trim(field).size())
                    {
                        if (i == col_orbper)
                        {
                            p->orbit->period = atof(field) * oneday;
                            if (!p->orbit->period)
                            {
                                delete p->orbit;
                                delete p;
                                p = nullptr;
                                break;
                            }
                        }
                        else if (i == col_sma) p->orbit->semimajor_axis = atof(field) * AU;
                        else if (i == col_rade) p->volumetric_mean_radius = atof(field) * earth_radius;
                        else if (i == col_radj) p->volumetric_mean_radius = atof(field) * jupiter_radius;
                        else if (i == col_mass_e) p->mass = atof(field) * earth_mass;
                        else if (i == col_mass_j) p->mass = atof(field) * jupiter_mass;
                        else if (i == col_eccn) p->orbit->eccentricity = atof(field);
                        else if (i == col_incl)
                        {
                            p_incl = atof(field) * fiftyseventh;
                        }
                        else if (i == col_transit) p->transiting = atoi(field) == 1;
                        else if (i == col_periepo)
                        {
                            p->orbit->epoch = atof(field);
                            p->orbit->mean_anomaly = 0;
                        }
                        else if (i == col_argperi) p->orbit->arg_periapsis = atof(field) * fiftyseventh;
                        else if (i == col_oblt) p->orbit->host_spin_orbit_angle = atof(field) * fiftyseventh;
                        else if (i == col_sptp) spectral_type = field;
                        else if (i == col_srad) star_radius = atof(field) * solar_radius;
                        else if (i == col_smass) star_mass = atof(field) * solar_mass;
                        else if (i == col_stemp) star_temp = atof(field);
                        else if (i == col_ra) star_ra = atof(field) * fiftyseventh;
                        else if (i == col_decl) star_decl = atof(field) * fiftyseventh;
                        else if (i == col_dist) star_dist = atof(field) * parsec;
                        else if (i == col_vmag) star_vmag = atof(field);
                    }
                }

                if (!comma) break;
                field = comma+1;
            }

            if (s)
            {
                if (!star_dist || (star_vmag > 1e28))
                {
                    if (s_is_new)
                    {
                        if (s->multisys)
                        {
                            s->multisys->unlink();
                            delete s->multisys;
                        }
                        delete s;
                    }
                    if (p) delete p;
                    continue;
                }

                s->type = star;
                if (!s->has_custom_name) strcpy(s->name, star_name.c_str());
                s->namelen = strlen(s->name);
                p->orbit->center = p->cenobj = s;

                s->right_ascension = star_ra;
                s->declination = star_decl;
                s->distance = star_dist;
                s->distance_known = true;
                s->mass = star_mass;
                s->estimate_BV(star_temp);
                s->estimate_UB(star_temp);
                s->volumetric_mean_radius = star_radius;
                assert(!isinf(s->volumetric_mean_radius));
                s->apparent_magnitude = star_vmag;
                double intrinsic_brightness = pow(magnbase, -s->apparent_magnitude) * pow(fmax(AU, s->distance) / parsec / 10, 2);
                s->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;
                strcpy(s->spectral_type, spectral_type.c_str());

                if (!s->mass) s->estimate_mass();
                if (!s->volumetric_mean_radius) s->estimate_radius();

                s->is_really_truly_in_visible_box(cels[0]->location);

                if (s_is_new)
                {
                    append_cel(s);
                    s->estimate_BV(star_temp);
                    s->estimate_UB(star_temp);
                    offset++;
                    if (offset >= max-1)
                    {
                        fclose(fp);
                        return num_added;
                    }
                }

                p->orbit->inclination = accepted_exoplanet_inclination(p_incl);
                if (p_incl == 90 * fiftyseventh && !p->transiting) p->orbit->inclination = 0;
            }

            if (s && p && p->orbit->period)
            {
                p->cenobj = s;
                bool HZ = p->is_in_con_HZ();

                // Show distance to planet on mouse hover.
                p->distance_known = true;

                // Estimate semimajor axis if unknown.
                if (!p->orbit->semimajor_axis) p->orbit->compute_semimajor_axis(p->mass);

                // Estimate planet type.
                p->classify(HZ, p->mass && p->volumetric_mean_radius);

                // Estimate radius if unknown.
                if (!p->volumetric_mean_radius) p->estimate_radius();

                // Estimate albedo and absolute magnitude.
                p->estimate_albedo_and_absmagn();
                p->set_color_from_type(HZ);

                // Estimate spin, shape, atmosphere and rings.
                p->setup_atm_ring_props(true);

                // Add planet to celestial bodies array.
                append_cel(p);
                offset++;
                num_added++;

                if (planet_celids.find(s->seqno) == planet_celids.end())
                    planet_celids[s->seqno] = std::vector<int>();
                planet_celids[s->seqno].push_back(p->seqno);

                std::stringstream lmss1;
                lmss1 << "Loaded " << num_added << " exoplanets from " << path << "...";
                mtx.lock();
                loading_msg = lmss1.str();
                mtx.unlock();
                if (offset >= max-1)
                {
                    fclose(fp);
                    return num_added;
                }
            }
            else delete p;
        }

        wasfirst = buffer[0];
    }

    fclose(fp);

    apply_exoplanet_names(planet_celids);

    return num_added;
}

int CatalogReader::read_starname_dat(CelestialObject **objects)
{
    std::ifstream input("starname.dat");
    if (!input) return 0;
    for (ncelobjs = 0; objects[ncelobjs]; ++ncelobjs);
    std::unordered_map<uint32_t, std::vector<int>> hd_index, hip_index;
    std::unordered_map<std::string, std::vector<int>> gliese_index, selector_index;
    const auto index_star = [&](int index)
    {
        if (objects[index]->deleted || objects[index]->typeclass() != class_star) return;
        const Star* star = static_cast<Star*>(objects[index]);
        if (star->HD) hd_index[star->HD].push_back(index);
        if (star->HIP) hip_index[star->HIP].push_back(index);
        if (star->Gliese[0]) gliese_index[star->Gliese].push_back(index);
        const auto alias = [&](const std::string& value)
        {
            const auto key = stellar_alias_key(value);
            if (!key.empty()) selector_index[key].push_back(index);
        };
        alias(star->name);
        alias(star->Bayer);
        alias(star->Flamsteed);
        alias(star->WD);
        for (const auto& value : star->catalog_aliases) alias(value);
    };
    for (int index = 0; objects[index]; ++index) index_star(index);
    std::unordered_set<Star*> assigned;
    bool official = false, aliases_only = false;
    int num_read = 0;
    std::string line;
    while (std::getline(input, line))
    {
        if (line.rfind("# BEGIN IAU WGSN", 0) == 0) { official = true; continue; }
        if (line.rfind("# END IAU WGSN", 0) == 0) { official = false; continue; }
        if (line == "# BEGIN CATALOG ALIASES") { aliases_only = true; continue; }
        if (line == "# END CATALOG ALIASES") { aliases_only = false; continue; }
        if (line.empty() || line[0] == '#') continue;
        const auto field = [&](size_t start, size_t length)
        {
            return start < line.size() ? trim(line.substr(start, length)) : std::string();
        };
        const std::string name = field(0, 25);
        const uint32_t hd = atoi(field(25, 7).c_str()), hip = atoi(field(33, 6).c_str());
        const std::string number = field(40, 8);
        const std::string gliese = number.empty() ? "" : "GJ " + number;
        const char component = line.size() > 39 && line[39] >= 'A' && line[39] <= 'Z' ? line[39] : 0;
        const std::string selector = stellar_alias_key(field(49, line.size()));
        if (name.empty()) continue;
        std::set<Star*> matches;
        std::vector<int> candidates;
        const auto collect = [&](const auto& table, const auto& key)
        {
            const auto found = table.find(key);
            if (found != table.end()) candidates.insert(candidates.end(), found->second.begin(), found->second.end());
        };
        if (hd) collect(hd_index, hd);
        if (hip) collect(hip_index, hip);
        if (!gliese.empty()) collect(gliese_index, gliese);
        if (!selector.empty()) collect(selector_index, selector);
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        for (int i : candidates)
        {
            if (objects[i]->deleted || objects[i]->typeclass() != class_star) continue;
            Star *star = static_cast<Star*>(objects[i]);
            bool match = (hd && star->HD == hd) || (hip && star->HIP == hip)
                || (!gliese.empty() && gliese == star->Gliese);
            if (!match && !selector.empty())
            {
                match = selector == stellar_alias_key(star->name) || selector == stellar_alias_key(star->Bayer)
                    || selector == stellar_alias_key(star->Flamsteed) || selector == stellar_alias_key(star->WD);
                for (const auto &alias : star->catalog_aliases)
                {
                    if (match) break;
                    match = selector == stellar_alias_key(alias);
                }
            }
            if (!match) continue;
            if (component)
            {
                if (star->multisys) star = star->multisys->get_member(component);
                else if (star->get_component() != component && !(component == 'A' && !star->get_component())) continue;
                if (!star || star->deleted) continue;
            }
            else if (star->multisys && star->get_component() > 'A')
            {
                Star *primary = star->multisys->get_member('A');
                if (primary && ((hd && primary->HD == hd) || (hip && primary->HIP == hip))) star = primary;
            }
            matches.insert(star);
            if (!official) break;
        }
        if (matches.size() != 1) continue;
        Star *star = *matches.begin();
        star->add_catalog_alias(name);
        if (!component || component == 'A')
        {
            if (!star->HD && hd && hd <= MAX_HD)
            {
                star->HD = hd;
                if (hdcache) hdcache[hd] = star;
            }
            if (!star->HIP && hip && hip <= MAX_HIP)
            {
                star->HIP = hip;
                if (hipcache) hipcache[hip] = star;
            }
        }
        if (!star->Gliese[0] && !gliese.empty()) snprintf(star->Gliese, sizeof(star->Gliese), "%s", gliese.c_str());
        index_star(star->seqno);
        if (aliases_only || assigned.count(star) ||
            (star->has_custom_name && (!official || star->user_edited || star->user_added))) continue;
        assigned.insert(star);
        if (name != star->name)
        {
            star->add_catalog_alias(star->name);
            snprintf(star->name, sizeof(star->name), "%s", name.c_str());
            ++num_read;
        }
        star->namelen = strlen(star->name);
        star->has_custom_name = true;
        index_star(star->seqno);
        if (star->multisys && star->multisys->get_member('A') == star)
        {
            for (char slot = 'B'; slot <= 'Z'; ++slot)
            {
                Star *companion = star->multisys->get_member(slot);
                if (!companion || companion->has_custom_name) continue;
                companion->assign_identifier_name();
                const std::string base = lop_component(star->name);
                if (trim(companion->name).empty() || trim(companion->name) == base)
                    snprintf(companion->name, sizeof(companion->name), "%s %c", base.c_str(), slot);
                companion->namelen = strlen(companion->name);
                index_star(companion->seqno);
            }
        }
    }
    return num_read;
}

// Rotation periods are independent of pole measurements. Preserve an existing pole;
// otherwise the display fallback is edge-on, without a measured-pole flag.
static void apply_rotation_fallback(Star* object, CelestialObject* observer)
{
    if (object->lock_equatorial_plane || object->rot_axis_known || object->known_poles) return;
    object->location.equatorial_plane = system_plane_from_incl_and_node(_pi / 2, 0,
        object->location.system_center - observer->location.system_center);
}

int CatalogReader::read_stellar_rotation_catalog(CelestialObject** objects)
{
    alienorum::CatalogLock catalog_lock(catalog_mutex);
    std::ifstream input("catalogs/StellarRotation/catalog.dat");
    if (!input || !objects || !objects[0]) return 0;
    // Wright et al. 2011, CDS J/ApJ/743/48: enrich exact, unambiguous identities only.
    std::unordered_map<std::string, std::set<Star*>> identities;
    for (int i = 0; objects[i]; ++i)
    {
        if (objects[i]->typeclass() != class_star) continue;
        Star* object = static_cast<Star*>(objects[i]);
        const auto add = [&](const std::string& key)
        {
            if (!key.empty()) identities[key].insert(object);
        };
        if (object->HD) add("HD " + std::to_string(object->HD));
        if (object->HIP) add("HIP " + std::to_string(object->HIP));
        add(trim(object->Gliese));
        add(trim(object->name));
        for (const auto& alias : object->catalog_aliases) add(alias);
    }
    struct Measurement
    {
        double days;
        std::string reference;
        bool conflict = false;
    };
    std::map<Star*, Measurement> measurements;
    std::string line;
    while (std::getline(input, line))
    {
        if (line.size() < 153 || line[0] == '#') continue;
        const std::string field = trim(line.substr(143, 5));
        double days = 0;
        if (!parse_numeric_value(field, days) || days <= 0) continue;
        std::set<Star*> matches;
        const auto match = [&](const std::string& key)
        {
            const auto found = identities.find(key);
            if (found != identities.end()) matches.insert(found->second.begin(), found->second.end());
        };
        const std::string hd = trim(line.substr(24, 6)), hip = trim(line.substr(31, 6));
        if (!hd.empty()) match("HD " + hd);
        if (!hip.empty()) match("HIP " + hip);
        const std::string gj = trim(line.substr(38, 7));
        if (!gj.empty()) match("GJ " + gj);
        match(trim(line.substr(0, 23)));
        if (matches.size() != 1) continue;
        Star* object = *matches.begin();
        const auto inserted = measurements.emplace(object, Measurement{days, trim(line.substr(149, 4))});
        if (!inserted.second && inserted.first->second.days != days) inserted.first->second.conflict = true;
    }
    int count = 0;
    for (const auto& entry : measurements)
    {
        Star* object = entry.first;
        const Measurement& measurement = entry.second;
        if (measurement.conflict) continue;
        if (object->stellar_rotation.is_object() && object->stellar_rotation.contains("period_seconds") &&
            object->stellar_rotation.value("source", std::string()) != "J/ApJ/743/48") continue;
        // Legacy caches have no provenance for their 25-day fallback. Preserve every
        // other existing positive period instead of replacing an authored value.
        if (!object->stellar_rotation.is_object() && object->sidereal_rotational_period > 0 &&
            object->sidereal_rotational_period != 25 * oneday) continue;
        object->sidereal_rotational_period = measurement.days * oneday;
        object->stellar_rotation["period_seconds"] = object->sidereal_rotational_period;
        object->stellar_rotation["estimated"] = false;
        object->stellar_rotation["source"] = "J/ApJ/743/48";
        object->stellar_rotation["reference"] = measurement.reference;
        apply_rotation_fallback(object, objects[0]);
        ++count;
    }
    return count;
}

static void calibrate_stellar_system_photometry(const json& system, const std::map<std::string, Star*>& members)
{
    if (!system.contains("photometry")) return;
    const auto& calibration = system.at("photometry");
    const double combined = calibration.at("combined_v_magnitude");
    const auto& reference_record = system.at("members").at(0);
    Star* reference = members.at(reference_record.at("label").get<std::string>());
    const double reference_temperature = reference->temperature;
    const auto luminosity = [](const json& record, const Star* object)
    {
        if (record.contains("luminosity")) return record.at("luminosity").get<double>();
        if (record.contains("radius"))
        {
            return pow(object->volumetric_mean_radius / solar_radius, 2) * pow(object->temperature / sun_temp, 4);
        }
        return Star::interpolate_mseq_lum(Star::get_mseqidx_from_mass(object->mass / solar_mass));
    };
    const double reference_luminosity = luminosity(reference_record, reference);
    std::map<Star*, double> weights;
    double total = 0;
    for (const auto& record : system.at("members"))
    {
        Star* object = members.at(record.at("label").get<std::string>());
        double weight = 1;
        json provenance = calibration;
        if (object != reference)
        {
            if (record.contains("relative_photometry"))
            {
                const auto& relative = record.at("relative_photometry");
                const double wavelength = relative.at("wavelength_m");
                weight = relative.contains("flux_ratio") ? relative.at("flux_ratio").get<double>()
                    : pow(10.0, -0.4 * relative.at("delta_magnitude").get<double>());
                // Convert the measured passband ratio to an estimated V ratio using stellar colors.
                weight *= blackbody_flux(object->temperature, V_band) / blackbody_flux(object->temperature, wavelength)
                    * blackbody_flux(reference_temperature, wavelength) / blackbody_flux(reference_temperature, V_band);
                provenance["relative_measurement"] = relative;
                provenance["method"] = "passband ratio with blackbody color estimate";
            }
            else
            {
                weight = luminosity(record, object) / reference_luminosity
                    * pow(reference_temperature / object->temperature, 4)
                    * blackbody_flux(object->temperature, V_band) / blackbody_flux(reference_temperature, V_band);
                provenance["method"] = "bolometric luminosity and blackbody color estimate";
            }
        }
        else provenance["method"] = "reference component in combined-light allocation";
        if (!std::isfinite(weight) || weight <= 0) throw std::runtime_error("Invalid stellar photometry weight");
        weights[object] = weight;
        total += weight;
        provenance["v_estimated"] = true;
        object->stellar_system["photometry"] = std::move(provenance);
    }
    for (const auto& [object, weight] : weights)
    {
        object->apparent_magnitude = combined - 2.5 * log10(weight / total);
        object->absolute_magnitude = object->apparent_magnitude - 5 * log10(object->distance / (10 * parsec));
        object->apparent_magnitude_estimated = true;
        object->stellar_system["photometry"]["component_v_magnitude"] = object->apparent_magnitude;
    }
}

static void inherit_companion_orbit_plane(Star& companion, const Rotation& previous_equator)
{
    Orbit& orbit = *companion.orbit;
    // An inherited orbit follows the primary's plane with zero relative tilt.
    orbit.heliocentric_inclination = orbit.heliocentric_node = 0;
    orbit.inclination = orbit.ascending_node = 0;
    const Rotation& primary_plane = orbit.center->location.local_system_plane;
    companion.location.local_system_plane = companion.location.orbital_plane = primary_plane;
    companion.lock_system_plane = false;

    const bool separate_spin = companion.rot_axis_known || companion.has_rotation_model()
        || (companion.user_edited && companion.known_poles)
        || (companion.stellar_rotation.is_object() && companion.stellar_rotation.value("inclination_supplied", false));
    if (separate_spin)
    {
        companion.location.equatorial_plane = previous_equator;
    }
    else
    {
        companion.location.equatorial_plane = primary_plane;
        companion.lock_equatorial_plane = false;
        companion.known_poles = false;
    }
}

int CatalogReader::read_stellar_systems(CelestialObject** objects)
{
    alienorum::CatalogLock catalog_lock(catalog_mutex);
    const json catalog = stellar_system_catalog();
    if (!catalog.contains("systems")) return 0;
    int count = 0;
    for (const auto& system : catalog.at("systems"))
    {
        const std::string identity = system.at("name");
        std::map<std::string, Star*> members;
        Star* root = nullptr;
        for (const auto& record : system.at("members"))
        {
            const std::string label = record.at("label");
            const std::string name = record.at("name");
            Star* object = nullptr;
            const unsigned hd = root ? 0 : system.value("hd", 0u);
            for (int i = 0; objects[i]; ++i)
            {
                if (objects[i]->typeclass() != class_star) continue;
                Star* candidate = static_cast<Star*>(objects[i]);
                if ((hd && candidate->HD == hd) || name == candidate->name ||
                    (candidate->stellar_system.is_object() &&
                     candidate->stellar_system.value("system", "") == identity &&
                     candidate->stellar_system.value("label", "") == label))
                {
                    object = candidate;
                    break;
                }
            }
            const bool created = !object;
            if (created)
            {
                object = new Star();
                append_cel(object);
            }
            const Rotation previous_equator = object->location.equatorial_plane;
            object->stellar_system = record;
            object->stellar_system["system"] = identity;
            object->has_custom_name = true;
            snprintf(object->name, sizeof(object->name), "%s", name.c_str());
            object->namelen = name.size();
            object->origname = name;
            object->add_catalog_alias(name);
            for (const auto& alias : record.value("aliases", json::array()))
                object->add_catalog_alias(alias.get<std::string>());
            members[label] = object;
            if (!root)
            {
                root = object;
                if (hd) root->HD = hd;
                root->HIP = system.value("hip", root->HIP);
                if (hd && hdcache) hdcache[hd] = root;
                if (root->HIP && hipcache) hipcache[root->HIP] = root;
                root->add_catalog_alias(identity);
                root->right_ascension = system.at("ra_deg").get<double>() * fiftyseventh;
                root->declination = system.at("dec_deg").get<double>() * fiftyseventh;
                root->distance = system.at("distance_pc").get<double>() * parsec;
                root->parallax = fiftyseventh / (3600 * system.at("distance_pc").get<double>());
                root->distance_known = true;
                root->epoch = J2000;
                root->stellar_system["astrometry"] =
                {
                    {"ra_deg", system.at("ra_deg")}, {"dec_deg", system.at("dec_deg")},
                    {"distance_pc", system.at("distance_pc")}, {"epoch_jd", J2000}
                };
                root->update_location(J2000_TIME_T);
                root->cenobj = root;
                if (!root->multisys) root->set_component('A', root);
            }
            else
            {
                Star* parent = members.at(record.at("parent").get<std::string>());
                char slot = object->get_component();
                if (!slot) slot = root->multisys->next_available();
                object->make_companion_of(parent, slot);
            }
            object->stellar_system["slot"] = static_cast<int>(object->get_component());
            if (record.contains("spectral_type"))
                snprintf(object->spectral_type, sizeof(object->spectral_type), "%s",
                    record.at("spectral_type").get<std::string>().c_str());
            if (record.contains("temperature"))
            {
                object->temperature = record.at("temperature");
                object->estimate_BV(object->temperature);
                object->estimate_UB(object->temperature);
            }
            if (record.contains("mass")) object->mass = record.at("mass").get<double>() * solar_mass;
            if (record.contains("radius")) object->volumetric_mean_radius = record.at("radius").get<double>() * solar_radius;
            if (!record.contains("temperature") && (created || !(object->temperature > 0)
                || record.contains("spectral_type") || record.contains("mass")))
            {
                const double index = record.contains("mass")
                    ? Star::get_mseqidx_from_mass(object->mass / solar_mass)
                    : Star::get_mseqidx_from_sptyp(object->spectral_type[0] ? object->spectral_type : "G2V");
                object->temperature = Star::interpolate_mseq_temp(index);
                object->estimate_BV(object->temperature);
                object->estimate_UB(object->temperature);
                object->stellar_system["temperature_estimated"] = true;
            }
            if (record.contains("apparent_magnitude"))
            {
                object->apparent_magnitude = record.at("apparent_magnitude");
                object->absolute_magnitude = object->apparent_magnitude - 5 * log10(object->distance / (10 * parsec));
                object->apparent_magnitude_estimated = false;
                if (object->stellar_parameters.is_object()) object->stellar_parameters.erase("absolute_magnitude_estimate");
            }
            else if (record.contains("luminosity"))
            {
                object->absolute_magnitude = 4.74 - 2.5 * log10(record.at("luminosity").get<double>())
                    - Star::bolometric_correction(object->estimate_temperature());
                object->apparent_magnitude = object->absolute_magnitude + 5 * log10(object->distance / (10 * parsec));
                object->apparent_magnitude_estimated = true;
            }
            else if (created)
            {
                const double index = Star::get_mseqidx_from_temp(object->temperature);
                object->absolute_magnitude = 4.74 - 2.5 * log10(Star::interpolate_mseq_lum(index))
                    - Star::bolometric_correction(object->temperature);
                object->apparent_magnitude = object->absolute_magnitude + 5 * log10(object->distance / (10 * parsec));
                object->apparent_magnitude_estimated = true;
            }
            if (!(object->mass > 0)) object->estimate_mass();
            if (!(object->volumetric_mean_radius > 0)) object->estimate_radius();
            if (record.contains("orbit"))
            {
                const auto& elements = record.at("orbit");
                Orbit* orbit = object->orbit;
                orbit->period = elements.value("period_days", 0.0) * oneday;
                orbit->semimajor_axis = elements.value("sma_au", elements.value("projected_au", 0.0)) * AU;
                orbit->eccentricity = elements.value("eccentricity", 0.0);
                orbit->epoch = elements.value("epoch_jd", J2000);
                orbit->arg_periapsis = elements.value("omega_deg", 0.0) * fiftyseventh;
                orbit->mean_anomaly = elements.value("anomaly_deg", 0.0) * fiftyseventh;
                const double total_mass = (object->mass + orbit->center->mass) / solar_mass;
                if (!orbit->semimajor_axis && orbit->period)
                    orbit->semimajor_axis = cbrt(total_mass * pow(orbit->period / oneyear, 2)) * AU;
                if (!orbit->period && orbit->semimajor_axis)
                    orbit->period = sqrt(pow(orbit->semimajor_axis / AU, 3) / total_mass) * oneyear;
                orbit->heliocentric_inclination_assumed = !elements.contains("inclination_deg");
                orbit->heliocentric_node_assumed = !elements.contains("node_deg");
                if (orbit->heliocentric_inclination_assumed && orbit->heliocentric_node_assumed)
                {
                    inherit_companion_orbit_plane(*object, previous_equator);
                }
                else
                {
                    orbit->heliocentric_inclination = elements.value("inclination_deg", 90.0) * fiftyseventh;
                    orbit->heliocentric_node = elements.value("node_deg", 0.0) * fiftyseventh;
                    const Rotation plane = system_plane_from_incl_and_node(orbit->heliocentric_inclination,
                        orbit->heliocentric_node, root->location.system_center - objects[0]->location.system_center);
                    object->location.orbital_plane = object->location.local_system_plane = plane;
                    object->location.equatorial_plane = plane;
                    object->known_poles = !orbit->heliocentric_inclination_assumed && !orbit->heliocentric_node_assumed;
                    object->lock_system_plane = true;
                    if (record.value("defines_system_plane", false))
                    {
                        root->location.local_system_plane = root->location.orbital_plane = plane;
                        if (!root->lock_equatorial_plane) root->location.equatorial_plane = plane;
                        root->lock_system_plane = true;
                        root->known_poles = object->known_poles;
                    }
                }
                object->stellar_system["orbit"]["period_estimated"] = !elements.contains("period_days");
                object->stellar_system["orbit"]["sma_estimated"] = !elements.contains("sma_au");
                object->stellar_system["orbit"]["node_assumed"] = orbit->heliocentric_node_assumed;
            }
            count++;
        }
        calibrate_stellar_system_photometry(system, members);
    }
    return count;
}

int CatalogReader::read_star_orbits_dat(CelestialObject **cels, int first_host)
{
    alienorum::CatalogLock catalog_lock(catalog_mutex);
    if (!first_host) read_stellar_systems(cels);
    std::string path = "catalogs" _FILESLASH "star_orbits.dat";
    char buffer[1024];
    char field[32];
    int num_read = 0;
    double f;

    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return 0;

    Star *A, *s;
    std::string str;
    int l;
    char last = 0, nxtlast = 0;
    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    numfails = 0;

    ExactStarSearchIndex orbit_lookup;
    if (!first_host)
    {
        for (int index = 0; cels[index]; ++index)
        {
            if (cels[index]->typeclass() != class_star) continue;
            auto* star = static_cast<Star*>(cels[index]);
            double arcseconds;
            // Alpha Centauri AB reference distance, Kervella et al. (2017), table 2.
            if (star->HD == 128620) arcseconds = 0.74717;
            // Atlas orbital parallax, Torres et al. (2025), table 6.
            else if (star->HIP == 17847) arcseconds = 0.007340;
            // Gaia parallaxes replacing erroneous Hipparcos solutions.
            else if (star->HIP == 85605) arcseconds = 0.001822;
            else if (star->HIP == 86961) arcseconds = 0.0706792;
            else if (star->HIP == 86963) arcseconds = 0.0707335;
            // Merle et al. (2024), Sect. 2.5, obtain an orbital parallax of 37 mas.
            else if (star->HIP == 12390 || !strcmp(star->Gliese, "GJ 105.4 B")) arcseconds = 0.037;
            // CNS5 609, 1562, 5267, 1288 and 3064.
            else if (star->HIP == 11072) arcseconds = 0.04291175;
            else if (star->HIP == 29810) arcseconds = 0.04481;
            else if (star->HIP == 105585) arcseconds = 0.03024;
            else if (!strcmp(star->Gliese, "GJ 3331 A")) arcseconds = 0.05046194;
            else if (!strcmp(star->Gliese, "GJ 3728 B")) arcseconds = 0.05154694;
            else continue;
            star->distance = parsec / arcseconds;
            star->parallax = arcseconds * fiftyseventh / 3600;
            star->distance_known = true;
            if (std::isfinite(star->apparent_magnitude) && std::abs(star->apparent_magnitude) < 99)
                star->absolute_magnitude = star->apparent_magnitude - 5 * log10(star->distance / (10 * parsec));
            star->update_location(simnow);
        }
    }

    // Link the orbits first so stellar rotation rows can use the resolved companion geometry.
    std::vector<std::string> spin_rows;
    size_t spin_index = 0;
    bool reading_spin_rows = false;
    while (true)
    {
        if (reading_spin_rows || !fgets(buffer, 1020, fp))
        {
            reading_spin_rows = true;
            if (spin_index == spin_rows.size()) break;
            snprintf(buffer, sizeof(buffer), "%s", spin_rows[spin_index++].c_str());
        }
        if (*buffer == '#') continue;
        if (!trim(buffer).size()) continue;

        read_field_onebased(buffer, 1, 23, field);
        std::string cenname = trim(field);
        read_field_onebased(buffer, 25, 47, field);
        std::string bdyname = trim(field);
        // The full-name columns follow the companion properties.
        const bool long_names = cenname.empty() && bdyname.empty();
        if (long_names)
        {
            char full_name[40];
            read_field_onebased(buffer, 249, 287, full_name);
            cenname = trim(full_name);
            read_field_onebased(buffer, 289, 327, full_name);
            bdyname = trim(full_name);
            if (cenname.empty() || bdyname.empty()) continue;
        }
        if (!reading_spin_rows && bdyname == "(stellar rotation)")
        {
            spin_rows.emplace_back(buffer);
            continue;
        }
        if (long_names) buffer[248] = '\0';
        const char* censtr = cenname.c_str();
        A = nullptr;
        // Catalog rows can only attach to exact identifiers or aliases, never fuzzy guesses.
        int sioxt = find_object(censtr, true, 9e29, 1, &orbit_lookup);
        if (sioxt >= 0)
        {
            A = (Star*)cels[sioxt];
        }

        if (!A)
        {
            if (showfails) std::cerr << "Warning: " << censtr << " not found in star catalog." << std::endl;
            continue;
        }

        if (A->seqno < first_host && !reading_spin_rows) continue;

        read_field_onebased(buffer, 65, 75, field);
        const auto supplied_angle = [](const std::string& value)
        {
            double angle = 0;
            return parse_numeric_value(value, angle);
        };
        const bool node_supplied = supplied_angle(trim(field));
        double ascending_node = atof(field) * fiftyseventh;

        read_field_onebased(buffer, 77, 87, field);
        const bool inclination_supplied = supplied_angle(trim(field));
        double inclination = inclination_supplied ? atof(field) * fiftyseventh : _pi / 2;
        const bool complete_pole = inclination_supplied && node_supplied;

        const char* bdystr = bdyname.c_str();
        if (bdyname == "(stellar rotation)")
        {
            const auto angle = [&](int first, int last, double& result)
            {
                read_field_onebased(buffer, first, last, field);
                double degrees = 0;
                const bool supplied = parse_numeric_value(field, degrees);
                if (supplied) result = degrees * fiftyseventh;
                return supplied;
            };
            double spin_inclination = _pi / 2, spin_node = 0;
            const bool has_inclination = angle(77, 87, spin_inclination);
            const bool inclination_assumed = strchr(field, '?') != nullptr;
            const bool supplied_spin_node = angle(65, 75, spin_node);
            const bool node_marked_assumed = strchr(field, '?') != nullptr;
            const bool had_spin_node = A->stellar_rotation.is_object()
                && A->stellar_rotation.value("node_supplied", false);
            if (!supplied_spin_node)
            {
                if (had_spin_node) spin_node = A->rot_heliocen_node;
                else if (A->orbit) spin_node = A->orbit->heliocentric_node;
            }
            // An omitted inclination retains an existing pole, or uses the edge-on fallback.
            // Never promote the fallback into the measured rotation-inclination fields.
            if (has_inclination || (!A->lock_equatorial_plane && !A->rot_axis_known && !A->known_poles))
            {
                if (A->orbit) A->update_location(simnow);
                A->location.equatorial_plane = system_plane_from_incl_and_node(spin_inclination, spin_node, stellar_sightline(*A));
                if (has_inclination)
                {
                    A->lock_equatorial_plane = true;
                    A->obliquity = spin_inclination;
                    A->equinox = spin_node;
                    A->rot_heliocen_incl = spin_inclination;
                    A->rot_heliocen_node = spin_node;
                }
            }
            if (has_inclination || supplied_spin_node)
                A->known_poles = has_inclination && (supplied_spin_node || had_spin_node);
            if (supplied_spin_node) A->rot_heliocen_node = spin_node;
            if (!A->stellar_rotation.is_object()) A->stellar_rotation = json::object();
            if (has_inclination || !A->stellar_rotation.contains("inclination_supplied"))
            {
                A->stellar_rotation["inclination_supplied"] = has_inclination;
                A->stellar_rotation["inclination_assumed"] = !has_inclination || inclination_assumed;
            }
            if (supplied_spin_node || !A->stellar_rotation.contains("node_supplied"))
            {
                A->stellar_rotation["node_supplied"] = supplied_spin_node;
                A->stellar_rotation["node_assumed"] = !supplied_spin_node || node_marked_assumed;
            }
            read_field_onebased(buffer, 49, 63, field);
            std::string period_text = trim(field);
            const bool estimated = !period_text.empty() && period_text.back() == '?';
            std::string unit;
            double period = 0;
            const bool has_period = parse_numeric_value(period_text, period, &unit);
            if (unit == "d") period *= oneday;
            else if (unit == "y") period *= oneyear;
            if (has_period && (unit.empty() || unit == "d" || unit == "y") &&
                std::isfinite(period) && period > 0)
            {
                A->sidereal_rotational_period = period;
                A->stellar_rotation["period_seconds"] = period;
                A->stellar_rotation["source"] = "star_orbits.dat";
                A->stellar_rotation["estimated"] = estimated;
                A->stellar_rotation.erase("reference");
            }
            continue;
        }

        const Point sightline = bdystr[0] == '('
            ? A->location.system_center - cels[0]->location.system_center
            : Point::from_ra_dec(A->right_ascension, A->declination, 1);
        const bool system_plane_entry = bdyname == "(system inclination)" || bdyname == "(companion orbit)"
            || strstr(bdystr, " disk") || strstr(bdystr, " disc") || strstr(bdystr, " belt");
        const bool inherit_system_plane = !inclination_supplied && !node_supplied && !system_plane_entry && bdystr[0] != '(';
        const Rotation new_orbital_plane = inherit_system_plane ? A->location.local_system_plane
            : system_plane_from_incl_and_node(inclination, ascending_node, sightline);
        if (!inherit_system_plane)
        {
            if (!A->lock_system_plane)
            {
                A->location.local_system_plane = new_orbital_plane;
                A->location.orbital_plane = A->location.local_system_plane;
                A->lock_system_plane = true;
            }
            if (!A->lock_equatorial_plane && !A->rot_axis_known)
            {
                A->location.equatorial_plane = A->location.local_system_plane;
                A->obliquity = 0;
            }
            A->known_poles = complete_pole;
        }

        s = nullptr;
        if (system_plane_entry)
        {
            A->has_disk = true;
            s = A;
        }
        if (s == A && A->has_disk)
        {
            A->disk_heliocen_inclination = inclination;
            A->disk_heliocen_node = ascending_node;
            A->location.local_system_plane = new_orbital_plane;
            if (!A->orbit) A->location.orbital_plane = new_orbital_plane;

            read_field_onebased(buffer, 101, 111, field);
            str = numeric_text(field);
            nxtlast = last = '\0';
            l = str.size();
            if (l) last = str.c_str()[l-1];
            if (l>1) nxtlast = str.c_str()[l-2];
            double disk_sma;
            if (nxtlast == 'A' && last == 'U') disk_sma = atof(field) * AU;
            else if (last == 's') disk_sma = atof(field) * (AU / parsec) * A->distance;
            else disk_sma = atof(field);
            if (disk_sma) A->disk_inner_edge_sma = disk_sma;
            s = A;
        }

        if (bdystr[0] == '(') continue;

        if (!A)
        {
            if (showfails) std::cerr << "FAILED to orbit " << bdyname << " around " << cenname << ": center not found." << std::endl;
            numfails++;
            continue;
        }

        if (!s && A->multisys && !long_names)
        {
            char comp = bdystr[strlen(bdystr)-1];
            if (comp > 'A' && comp <= 'Z') s = A->multisys->get_member(comp);
        }
        if (!s)
        {
            sioxt = find_object(bdystr, true, 9e29, 1, first_host ? nullptr : &orbit_lookup);
            if (sioxt >= 0)
            {
                s = (Star*)cels[sioxt];
            }
        }

        // The sequential B label denotes 19 Lyn Ab in star_orbits.dat.
        // The separately resolved HD 57102 cannot be the 2.26-day inner object.
        if (A->HD == 57103 && s && s->HD == 57102 && bdyname == "19 Lyn B") s = nullptr;
        if (s == A)
        {
            ++numfails;
            continue;
        }
        if (s && s->distance > 0 && A->distance > 0)
        {
            Point primary_direction = Point::from_ra_dec(A->right_ascension, A->declination, 1);
            Point member_direction = Point::from_ra_dec(s->right_ascension, s->declination, 1);
            const double cosine = primary_direction.x * member_direction.x +
                primary_direction.y * member_direction.y + primary_direction.z * member_direction.z;
            const Point separation = primary_direction * A->distance - member_direction * s->distance;
            // Preserve wide nearby systems, but reject stars far apart both on the sky and in space.
            if (cosine < cos(fiftyseventh) && separation.magnitude() > parsec)
            {
                if (showfails) std::cerr << "Rejected orbit for " << bdyname << " around " << cenname
                    << ": catalog positions describe different systems." << std::endl;
                numfails++;
                continue;
            }
        }

        bool s_is_new = false;
        int bs = trim(buffer).size();
        if (bs >= 180)
        {
            if (!s)
            {
                s = new Star();
                append_cel(s);
                s_is_new = true;
            }

            // Orbit identifiers locate objects; existing display names retain their priority.
            if (s_is_new)
            {
                strcpy(s->name, bdyname.c_str());
                s->has_custom_name = bdyname.rfind("HD", 0) != 0;
            }
            s->namelen = strlen(s->name);
            if (s_is_new && bdyname.rfind("HD", 0) == 0)
            {
                char *number_end = nullptr;
                const unsigned long hd = strtoul(bdystr + 2, &number_end, 10);
                if (hd > 0 && hd <= MAX_HD && number_end && *number_end == '\0')
                {
                    s->HD = hd;
                    if (hdcache)
                    {
                        hdcache[hd] = s;
                    }
                }
            }
            s->distance_known = true;
            read_field_onebased(buffer, 161, 175, field);
            strcpy(s->spectral_type, trim(field).c_str());
            read_field_onebased(buffer, 177, 191, field);
            f = atof(field);
            const bool has_visual_magnitude = parse_numeric_value(field, f);
            if (has_visual_magnitude) s->absolute_magnitude = f;
            double msun=0, rsun=0, lum=0, tempK=0;
            bool has_bolometric_luminosity = false;
            if (bs >= 193)
            {
                read_field_onebased(buffer, 193, 203, field);
                msun = atof(field);
                s->mass = msun * solar_mass;
            }
            if (bs >= 205)
            {
                read_field_onebased(buffer, 205, 215, field);
                rsun = atof(field);
                s->volumetric_mean_radius = rsun * solar_radius;
                assert(!isinf(s->volumetric_mean_radius));
            }
            if (bs >= 217)
            {
                read_field_onebased(buffer, 217, 227, field);
                lum = atof(field);
                has_bolometric_luminosity = lum > 0;
            }
            if (bs >= 229)
            {
                read_field_onebased(buffer, 229, 238, field);
                tempK = atof(field);
                if (tempK)
                {
                    s->temperature = tempK;
                    s->estimate_BV(tempK);
                    s->estimate_UB(tempK);
                }
            }

            const bool missing_visual_magnitude = !has_visual_magnitude &&
                (!std::isfinite(s->absolute_magnitude) || fabs(s->absolute_magnitude) >= 99 ||
                    (s->absolute_magnitude == 0 && s->apparent_magnitude >= 99));
            if (s_is_new || missing_visual_magnitude)
            {
                double mseqi = 0;
                int mseqn = 0;

                double mseqim=0, mseqir=0, mseqil=0, mseqit=0;
                if (msun)
                {
                    mseqi += (mseqim = Star::get_mseqidx_from_mass(msun));
                    mseqn++;
                }
                if (rsun)
                {
                    mseqi += (mseqir = Star::get_mseqidx_from_rad(rsun));
                    mseqn++;
                }
                if (lum)
                {
                    mseqi += (mseqil = Star::get_mseqidx_from_lum(lum));
                    mseqn++;
                }
                if (tempK)
                {
                    mseqi += (mseqit = Star::get_mseqidx_from_temp(tempK));
                    mseqn++;
                }

                if (mseqn)
                {
                    mseqi /= mseqn;
                    // Filter out white dwarfs and brown dwarfs.
                    if (
                        (!msun  || fabs(mseqim - mseqi) < 7 )
                        && (!rsun  || fabs(mseqir - mseqi) < 7 )
                        && (!lum   || fabs(mseqil - mseqi) < 7 )
                        && (!tempK || fabs(mseqit - mseqi) < 7 )
                    )
                    {
                        if (!msun ) s->mass = Star::interpolate_mseq_mass(mseqi) * solar_mass;
                        if (!rsun ) s->volumetric_mean_radius = Star::interpolate_mseq_rad(mseqi) * solar_radius;
                        if (!lum) lum = Star::interpolate_mseq_lum(mseqi);
                        if (!tempK)
                        {
                            tempK = Star::interpolate_mseq_temp(mseqi);
                            s->temperature = tempK;
                            s->estimate_BV(tempK);
                            s->estimate_UB(tempK);
                        }
                    }
                }
            }
            // Published radius and temperature override a main-sequence guess.
            if (!has_bolometric_luminosity && rsun > 0 && tempK > 0)
            {
                lum = rsun * rsun * pow(tempK / sun_temp, 4);
            }
            // Luminosities are bolometric; the cache stores absolute visual magnitudes.
            // Explicit visual measurements, including zero, always take priority.
            if (!has_visual_magnitude && lum > 0)
            {
                const double effective_temperature = tempK > 0 ? tempK : s->estimate_temperature();
                s->absolute_magnitude = 4.74 - log(lum) * invlogmagnbase
                    - Star::bolometric_correction(effective_temperature);
            }
            if (!has_visual_magnitude) estimate_catalog_absolute_magnitude(*s, false, msun > 0);
        }
        else if (!s)
        {
            if (showfails) std::cerr << "FAILED to orbit " << bdyname << " around " << cenname << ": member not found and insufficient data to construct new." << std::endl;
            numfails++;
            continue;
        }
        if (!s->orbit) s->orbit = new Orbit();
        s->orbit->center = A;
        s->orbit->heliocentric_inclination = inclination;
        s->orbit->heliocentric_node = ascending_node;
        s->orbit->heliocentric_inclination_assumed = !inclination_supplied;
        s->orbit->heliocentric_node_assumed = !node_supplied;
        const Rotation previous_equator = s->location.equatorial_plane;

        char comp = 0;
        if (!A->multisys)
        {
            A->set_component('A', A);
        }
        else
        {
            comp = A->multisys->is_member(s);
        }

        if (!comp)
        {
            comp = 'B';
            while (comp <= 'Z' && A->multisys->get_member(comp))
            {
                comp++;
            }
        }
        if (comp <= 'Z')
        {
            s->make_companion_of(A, comp);
            const std::string primary_id = std::string("HD") + std::to_string(A->HD);
            if (!s->has_custom_name && A->HD && bdyname == primary_id + " " + comp
                && (!s->HD || s->HD == A->HD) && s->BayerGrkno < 0
                && s->FlamsteedNo <= 0 && s->GouldNo <= 0 && !strlen(s->Gliese))
            {
                const std::string display = lop_component(A->name) + " " + comp;
                strcpy(s->name, display.c_str());
                s->namelen = display.size();
                s->origname = display;
            }
        }
        if (!s->orbit) continue;

        read_field_onebased(buffer, 49, 63, field);
        str = numeric_text(field);
        last = '\0';
        l = str.size();
        if (l) last = str.c_str()[l-1];
        if (last == 'y') f = atof(field) * oneyear;
        else if (last == 'd') f = atof(field) * oneday;
        else f = atof(field);
        const double supplied_period = f;
        if (f && s->orbit) s->orbit->period = f;

        read_field_onebased(buffer, 89, 99, field);
        if (parse_numeric_value(field, f)) s->orbit->arg_periapsis = f * fiftyseventh;

        read_field_onebased(buffer, 101, 111, field);
        str = numeric_text(field);
        nxtlast = last = '\0';
        l = str.size();
        if (l) last = str.c_str()[l-1];
        if (l>1) nxtlast = str.c_str()[l-2];
        if (nxtlast == 'A' && last == 'U') f = atof(field) * AU;
        else if (last == 's') f = atof(field) * (AU / parsec) * A->distance;
        else f = atof(field);
        if (f && s->orbit) s->orbit->semimajor_axis = f;
        // Use only a relative axis and period supplied together on this row.
        // A previously computed axis would just reproduce the assumed mass.
        if (f > 0 && supplied_period > 0 && A->mass > 0 && !(s->mass > 0) &&
            (last != 's' || A->distance_known))
        {
            const double total = 4 * _pi * _pi * f * f * f / (G * supplied_period * supplied_period);
            apply_orbital_mass(*s, total - A->mass, "Relative stellar orbit and primary mass");
        }


        read_field_onebased(buffer, 113, 123, field);
        if (parse_numeric_value(field, f)) s->orbit->eccentricity = f;

        read_field_onebased(buffer, 125, 143, field);
        if (parse_numeric_value(field, f)) s->orbit->mean_anomaly = f * fiftyseventh;

        read_field_onebased(buffer, 145, 160, field);
        str = trim(field);
        if (str.rfind("JD", 0) == 0)
        {
            if (parse_numeric_value(str.substr(2), f)) s->orbit->epoch = f;
        }
        else if (parse_numeric_value(str, f))
        {
            s->orbit->epoch = (f - 2000) * (oneyear / oneday) + J2000;
        }

        if (inherit_system_plane)
        {
            inherit_companion_orbit_plane(*s, previous_equator);
        }
        else
        {
            s->location.equatorial_plane = s->location.orbital_plane = s->location.local_system_plane = new_orbital_plane;
            // std::cout << "Set " << s->name << " incl=" << (inclination * fiftyseven) << " node=" << (ascending_node * fiftyseven) << std::endl;

            if (!A->multisys || s == A->multisys->get_member('B'))
            {
                A->location.equatorial_plane = A->location.orbital_plane = A->location.local_system_plane = new_orbital_plane;
                // std::cout << "Also set " << A->name << " incl=" << (inclination * fiftyseven) << " node=" << (ascending_node * fiftyseven) << std::endl;
            }

            s->lock_system_plane = true;
            s->lock_equatorial_plane = true;
            s->obliquity = 0;
            s->equinox = 0;
            A->known_poles = s->known_poles = complete_pole;
        }

        // Later rows can refer to a companion just created or renamed above.
        orbit_lookup.add(A->seqno, *A);
        orbit_lookup.add(s->seqno, *s);
        num_read++;
    }
    fclose(fp);

    if (numfails && !showfails) std::cout << "There were " << numfails
        << " star orbits that could not be applied. To see them, re-run Alienorum with the `orbfails` command like argument."
        << std::endl;

    return num_read;
}

static void apply_body_metadata(CelestialObject* body, const json& record)
{
    // Recognize catalog photometry retained by older saves without changing an edited color.
    const auto color = record.find("BVmag");
    if (color != record.end() && color->is_number())
    {
        const double measured = color->get<double>();
        if (std::isfinite(measured) && std::abs(body->BV_color - measured) <= 1e-12)
        {
            body->is_bv_observed = true;
            body->lock_bv_color = true;
        }
    }
    body->home_world = record.value("home_world", body->home_world);
    body->map_inverted = record.value("map_inverted", body->map_inverted);
    body->orbit_center_codes = record.value("orbit_center_codes", body->orbit_center_codes);
    body->known_poles = record.value("known_poles", body->known_poles);
    if (const auto model = record.find("RotationModel"); model != record.end()) body->set_rotation_model(*model);
    if (body->typeclass() == class_planet || body->typeclass() == class_moon)
    {
        auto* planet = static_cast<Planet*>(body);
        const auto season = record.find("SeasonalPressure");
        const auto pressure = record.find("SurfacePressure");
        if (season != record.end() && pressure != record.end() && pressure->is_number()
            && !planet->has_seasonal_pressure() && !planet->user_added
            && record.value("AsteroidNumber", planet->asteroid_no) == planet->asteroid_no)
        {
            Atmosphere::SeasonalPressure curve;
            const double peak = pressure->get<double>();
            if (std::isfinite(peak) && peak >= 0 && curve.from_json(*season))
            {
                if (!planet->atm || !planet->atm->pressure_supplied) planet->set_surface_pressure_reference(peak);
                auto* atmosphere = planet->ensure_atmosphere();
                atmosphere->seasonal_pressure = std::move(curve);
                const auto gases = record.find("AtmosphereComposition");
                if (!atmosphere->comp && gases != record.end() && gases->is_object())
                    atmosphere->ensure_composition()->from_json(*gases);
            }
        }
        planet->surface_map_url = record.value("DeferredSurfMap", planet->surface_map_url);
        const auto water_reference = record.find("WaterCoverageReference");
        if (water_reference != record.end() && water_reference->is_string())
        {
            if (!planet->surface_geology.is_object()) planet->surface_geology = json::object();
            planet->surface_geology["water_coverage_reference"] = *water_reference;
        }
        if (!std::isfinite(planet->bond_albedo))
        {
            const auto bond = record.find("BondAlbedo");
            if (bond != record.end() && bond->is_number())
            {
                const double value = bond->get<double>();
                if (value >= 0 && value <= 1) planet->bond_albedo = value;
            }
        }
        planet->bump_has_bathymetry = record.value("BumpHasBathymetry", planet->bump_has_bathymetry);
        // Older universe saves acquire calibration from the local catalog.
        // An explicitly saved height, including zero, keeps its associated offset.
        if (!std::isfinite(planet->bump_height))
        {
            const auto height = record.find("BumpHeight"), offset = record.find("BumpOffset");
            if (height != record.end() && height->is_number())
            {
                const double value = height->get<double>();
                if (std::isfinite(value) && value >= 0)
                {
                    planet->bump_height = value;
                    if (offset != record.end() && offset->is_number() && std::isfinite(offset->get<double>()))
                    {
                        planet->bump_offset = offset->get<double>();
                    }
                }
            }
        }
        const auto texture = record.find("PlantCrownTexture");
        const auto saved_texture = record.find("plant_crown_texture");
        auto& supplied = static_cast<Planet*>(body)->plant_crown_texture;
        if (!supplied.is_object())
        {
            if (texture != record.end() && texture->is_object()) supplied = *texture;
            else if (saved_texture != record.end() && saved_texture->is_object()) supplied = *saved_texture;
        }
    }
    if (body->typeclass() == class_star && record.contains("catalog_aliases"))
    {
        for (const auto& alias : record.at("catalog_aliases")) static_cast<Star*>(body)->add_catalog_alias(alias.get<std::string>());
    }
}

static void apply_stellar_surface_metadata(Star* body, const json& record)
{
    apply_body_metadata(body, record);
    // Shared surface fields belong to CelestialObject; planetary storage is absent on stars.
    struct Field
    {
        const char* key;
        double CelestialObject::*member;
        double scale;
    };
    const Field fields[] =
    {
        {"ABSMG", &CelestialObject::absolute_magnitude, 1},
        {"BVmag", &CelestialObject::BV_color, 1},
        {"UBmag", &CelestialObject::UB_color, 1},
        {"Mass", &CelestialObject::mass, 1000},
        {"VolMeanRad", &CelestialObject::volumetric_mean_radius, 1},
        {"SurfaceTemperature", &CelestialObject::temperature, 1},
        {"RotationPeriod", &CelestialObject::sidereal_rotational_period, 1},
        {"Oblateness", &CelestialObject::oblateness, 1},
        {"Obliquity", &CelestialObject::obliquity, fiftyseventh},
        {"Equinox", &CelestialObject::equinox, fiftyseventh}
    };
    for (const auto& field : fields)
    {
        try
        {
            const double value = record.at(field.key).get<double>();
            if (!std::isfinite(value)) continue;
            body->*(field.member) = value * field.scale;
            if (!strcmp(field.key, "BVmag")) body->is_bv_observed = body->lock_bv_color = true;
        }
        catch (...) { ; }
    }
    try
    {
        body->epoch = local_catalog_epoch(record);
        if (body->orbit) body->orbit->epoch = body->epoch;
    }
    catch (...) { ; }
    if (body->has_rotation_model()) return;
    try
    {
        const double ra = record.at("NorthPoleRA").get<double>() * fiftyseventh;
        const double decl = record.at("NorthPoleDecl").get<double>() * fiftyseventh;
        const Point pole = Point::from_ra_dec(ra, decl, light_year * 1e29, 0);
        body->location.equatorial_plane = align_points_3d(pole, yaxis, center);
        body->lock_equatorial_plane = body->known_poles = true;
    }
    catch (...) { ; }
}

void CatalogReader::apply_local_catalog_metadata(CelestialObject** objects)
{
    std::ifstream file("catalogs/planets.json");
    if (!file || !objects) return;
    json records;
    file >> records;
    normalize_uncertain_numbers(records);
    std::unordered_multimap<std::string_view, CelestialObject*> objects_by_name;
    for (int i = 0; objects[i]; ++i) objects_by_name.emplace(objects[i]->name, objects[i]);
    for (const auto& record : records)
    {
        const std::string name = record.value("BODYNAME", "");
        const auto matches = objects_by_name.equal_range(name);
        for (auto it = matches.first; it != matches.second; ++it)
            apply_body_metadata(it->second, record);
    }
}

int CatalogReader::read_local_planets(CelestialObject **cels, int max, CelestialObject* must_orbit, CelestialObject* mustnt_orbit)
{
    std::fstream fs(std::string("catalogs" _FILESLASH "planets.json"), std::ios::in);
    if (!fs) throw 0xbadf12e;
    int result = 0, offset;
    json planets;
    fs >> planets;
    normalize_uncertain_numbers(planets);
    int i, j, k, n = planets.size();
    bool createnew;
    Planet *p;
    Moon *m = nullptr;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    std::unordered_map<std::string, int> center_indices;
    std::unordered_map<unsigned int, int> asteroid_indices;
    if (!must_orbit)
    {
        for (int index = 0; cels[index]; ++index)
        {
            if (cels[index]->typeclass() != class_planet) continue;
            const auto number = static_cast<const Planet*>(cels[index])->asteroid_no;
            if (number) asteroid_indices.emplace(number, index);
        }
    }

    for (i=0; i<n; i++)
    {
        json pl = planets[i];
        std::string bodyname, cenname, mapurl;
        m = nullptr;
        try
        {
            pl.at("BODYNAME").get_to(bodyname);
            cenname = "";
            try
            {
                pl.at("CENTER_OF_ORBIT").get_to(cenname);
            }
            catch (...) { ; }
            if (must_orbit && cenname.empty()) continue;
            const auto asteroid_number = pl.value("AsteroidNumber", 0u);
            if (asteroid_number)
            {
                const auto asteroid = asteroid_indices.find(asteroid_number);
                if (asteroid == asteroid_indices.end()) continue;
                j = asteroid->second;
            }
            else
            {
                j = cenname.empty() ? find_object(bodyname.c_str(), false, 9e+29, 0) : -1;
            }
            k = -1;
            if (cenname.size())
            {
                const auto cached = center_indices.find(cenname);
                k = cached != center_indices.end() ? cached->second : find_object(cenname.c_str(), false, 9e+29, 0);
                // Successful matches remain first in catalog order as bodies are
                // appended. Retry absent centers after subsequent additions.
                if (k >= 0) center_indices.emplace(cenname, k);
            }
            if (must_orbit && (k<0 || must_orbit != cels[k])) continue;
            if (k>=0 && mustnt_orbit == cels[k]) continue;

            if (j < 0 || k >= 0)                // Name not taken or center of orbit,
            {
                // create new.
                if (k < 0) throw 0xbadda7a;     // Future expansion.
                if (cels[k]->type == galaxy)
                    throw 0xbadda7a;            // Future expansion.
                if (cels[k]->type == star)
                {
                    p = new Planet();
                    p->type = rocky;
                }
                else
                {
                    m = new Moon();
                    p = m;
                    p->type = rocky;
                }
                memset(p->name, 0, 32);
                strcpy(p->name, bodyname.c_str());
                p->namelen = strlen(p->name);
                if (k >= 0)
                {
                    p->orbit = new Orbit;
                    p->orbit->center = cels[k];
                }

                append_cel(p);
                offset++;
                result++;
                createnew = true;
            }
            else                                // Name taken and no center specified,
            {
                // update existing.
                if (cels[j]->typeclass() == class_star)
                {
                    apply_stellar_surface_metadata(static_cast<Star*>(cels[j]), pl);
                    continue;
                }
                p = (Planet*)cels[j];
                m = (p->typeclass() == class_moon) ? ((Moon*)p) : nullptr;
                createnew = false;
            }

            apply_body_metadata(p, pl);

            try
            {
                double ra, decl;
                pl.at("NorthPoleRA").get_to(ra);
                pl.at("NorthPoleDecl").get_to(decl);

                ra *= fiftyseventh;
                decl *= fiftyseventh;

                Point pole = Point::from_ra_dec(ra, decl, light_year*1e29, 0);
                p->location.equatorial_plane = align_points_3d(pole, yaxis, center);
                p->lock_equatorial_plane = true;
                p->known_poles = true;
            }
            catch (...) { ; }
            if (asteroid_number)
                apply_asteroid_physical_properties(*p, pl);

            try { pl.at("ABSMG").get_to(p->absolute_magnitude); } catch (...) { ; }
            try { pl.at("ArgPeri").get_to(p->orbit->arg_periapsis); p->orbit->arg_periapsis *= fiftyseventh; } catch (...) { ; }
            try { pl.at("AscNode").get_to(p->orbit->ascending_node); p->orbit->ascending_node *= fiftyseventh; } catch (...) { ; }

            try { pl.at("BVmag").get_to(p->BV_color); p->lock_bv_color = true; p->is_bv_observed = true; }
            catch (...) { if (createnew) p->BV_color = p->orbit->center->BV_color; }
            try { pl.at("UBmag").get_to(p->UB_color); } catch (...) { if (createnew) p->UB_color = p->orbit->center->UB_color; }
            try { pl.at("CloudsStatic").get_to(p->static_clouds); } catch (...) { ; }
            try { pl.at("Eccentricity").get_to(p->orbit->eccentricity); } catch (...) { ; }
            try { p->orbit->epoch = p->epoch = local_catalog_epoch(pl); } catch (...) { ; }
            try { double pre; pl.at("EqPrecession").get_to(pre); p->precession = pre ? (_pi * 2 / pre / oneyear) : 0; } catch (...) { ; }
            try { double pre; pl.at("NodePrecession").get_to(pre); p->orbit->prec_node = pre ? (_pi * 2 / pre / oneyear) : 0; } catch (...) { ; }
            try { double pro; pl.at("ArgPeriProcession").get_to(pro); p->orbit->proc_argperi = pro ? (_pi * 2 / pro / oneyear) : 0; } catch (...) { ; }
            try { pl.at("Equinox").get_to(p->equinox); p->equinox *= fiftyseventh; } catch (...) { ; }
            try { pl.at("HasWater").get_to(p->has_water); p->has_water_supplied = true; } catch (...) { ; }
            try { pl.at("Incl").get_to(p->orbit->inclination); p->orbit->inclination *= fiftyseventh; } catch (...) { ; }
            try { pl.at("J2").get_to(p->J2); } catch (...) { ; }
            try { pl.at("Lon_J2000_offset").get_to(p->lon_J2000_offset); p->lon_J2000_offset *= fiftyseventh; } catch (...) { ; }
            try
            {
                pl.at("Mass").get_to(p->mass);
                p->mass *= 1000;
            } catch (...) { ; }
            try { pl.at("MeanAnom").get_to(p->orbit->mean_anomaly); p->orbit->mean_anomaly *= fiftyseventh; } catch (...) { ; }
            try { pl.at("Oblateness").get_to(p->oblateness); } catch (...) { ; }
            try { pl.at("Obliquity").get_to(p->obliquity); p->obliquity *= fiftyseventh; } catch (...) { ; }
            try { pl.at("OrbitPeriod").get_to(p->orbit->period); } catch (...) { ; }
            try { pl.at("Overcast").get_to(p->overcast); } catch (...) { ; }
            try
            {
                pl.at("RotationPeriod").get_to(p->sidereal_rotational_period);
                p->estimated_rotation_period = 0;
            }
            catch (...) { ; }
            try { pl.at("SEMIMAJOR_AXIS").get_to(p->orbit->semimajor_axis); } catch (...) { ; }
            try { pl.at("SurfaceTemperature").get_to(p->temperature); p->temperature_supplied = true; } catch (...) { ; }
            // Atmosphere. Read into locals first and only build the object if the record really
            // carries something: most bodies in planets.json have no atmospheric keys at all and
            // must come out with atm == nullptr rather than the struct's one-atmosphere default.
            {
                bool has_atm = false;
                double a_pressure = 0, a_tau = 0, a_partic = 0;
                try
                {
                    pl.at("SurfacePressure").get_to(a_pressure);
                    has_atm = true;
                }
                catch (...) { ; }
                try
                {
                    pl.at("AtmosphericTau").get_to(a_tau);
                    has_atm = true;
                }
                catch (...) { ; }
                try
                {
                    pl.at("Particulates").get_to(a_partic);
                    has_atm = true;
                }
                catch (...) { ; }
                if (has_atm)
                {
                    Atmosphere *a = p->ensure_atmosphere();
                    if (std::isfinite(a_pressure) && a_pressure >= 0)
                    {
                        a->surface_pressure = a_pressure;
                        a->pressure_supplied = pl.contains("SurfacePressure");
                    }
                    a->tau = a_tau;
                    a->particulates = a_partic;
                }

                // A composition may sit at the top level of the record, alongside the flat keys
                // above, which is how planets.json spells it.
                try
                {
                    json jc = pl.at("AtmosphereComposition");
                    p->ensure_atmosphere()->ensure_composition()->from_json(jc);
                }
                catch (...) { ; }

                // Or the whole thing as one "Atmosphere" object, optionally holding a
                // "Composition". Read last so it wins over the flatter spellings above.
                try
                {
                    json ja = pl.at("Atmosphere");
                    p->ensure_atmosphere()->from_json(ja);
                }
                catch (...) { ; }
            }

            try { pl.at("PlantTrunkHeight").get_to(p->plant_trunk_height); } catch (...) { ; }
            try { pl.at("PlantTrunkWidth").get_to(p->plant_trunk_width); } catch (...) { ; }
            try { pl.at("PlantCrownSize").get_to(p->plant_crown_size); } catch (...) { ; }
            try { pl.at("PlantCrownOblateness").get_to(p->plant_crown_oblateness); } catch (...) { ; }
            
            try { pl.at("VolMeanRad").get_to(p->volumetric_mean_radius); } catch (...) { ; }
            try { pl.at("RingRadius").get_to(p->ring_radius); p->ring_radius *= 1000; p->ring_status_known = true; } catch (...) { ; }
            try { pl.at("TransparentClouds").get_to(p->transparent_clouds); } catch (...) { ; }
            try { pl.at("transparent_clouds").get_to(p->transparent_clouds); } catch (...) { ; }
            try { pl.at("vegetation_r").get_to(p->vegetation_r); } catch (...) { ; }
            try { pl.at("vegetation_g").get_to(p->vegetation_g); } catch (...) { ; }
            try { pl.at("vegetation_b").get_to(p->vegetation_b); } catch (...) { ; }
            try { pl.at("veg_min_temp").get_to(p->veg_min_temp); } catch (...) { ; }
            try { pl.at("veg_max_temp").get_to(p->veg_max_temp); } catch (...) { ; }
            if (!std::isfinite(p->veg_min_temp)) p->veg_min_temp = 278;
            if (!std::isfinite(p->veg_max_temp)) p->veg_max_temp = 310;
            p->veg_min_temp = std::clamp(p->veg_min_temp, ORGANIC_LIFE_MIN_TEMP_K, ORGANIC_LIFE_MAX_TEMP_K);
            p->veg_max_temp = std::clamp(p->veg_max_temp, p->veg_min_temp, ORGANIC_LIFE_MAX_TEMP_K);
            // try { pl.at("").get_to(p->); } catch (...) { ; }

            if (m)
            {
                try { pl.at("Depth" ).get_to(m->depth ); m->depth  *= 1000; } catch (...) { ; }
                try { pl.at("Width" ).get_to(m->width ); m->width  *= 1000; } catch (...) { ; }
                try { pl.at("Height").get_to(m->height); m->height *= 1000; } catch (...) { ; }
                try { pl.at("Major" ).get_to(m->major_moon); } catch (...) { ; }
                if (!m->orbit) std::cout << "WARNING: " << m->name << " has no orbit." << std::endl << std::flush;
                if (m->orbit && !m->sidereal_rotational_period) m->sidereal_rotational_period = m->orbit->period;
                if (!pl.contains("VolMeanRad") && m->depth > zero_isnt_really_zero
                    && m->width > zero_isnt_really_zero && m->height > zero_isnt_really_zero)
                    m->volumetric_mean_radius = pow(m->depth * m->width * m->height, 1.0/3.0) * 0.5;
                assert(!isinf(m->volumetric_mean_radius));
            }

            const char *mapkeys[6] = {"SurfMap", "CloudMap", "BumpMap", "NightMap", "RingColorMap", "RingTranspMap"};
            const char *mapsuffs[6] = {"_surf", "_clouds", "_bump", "_night", "_ring", "_ringx"};

            for (j=0; j<6; j++)
            {
                try
                {
                    pl.at(mapkeys[j]).get_to(mapurl);
                    if (mapurl.rfind("maps/", 0) == 0) continue; // Bundled local numeric maps.
                    if (mapurl.c_str())
                    {
                        std::string destdir = (std::string)"maps/";
                        std::string destfname;
                        if (!strcasecmp(mapurl.substr(mapurl.size()-4).c_str(), ".png"))
                            destfname = destdir + std::string(p->name) + std::string(mapsuffs[j]) + std::string(".png");
                        else destfname = destdir + std::string(p->name) + std::string(mapsuffs[j]) + std::string(".jpg");
                        if (!strcmp(mapkeys[j], "CloudMap"))
                        {
                            p->cloud_map_url = mapurl;
                            check_and_download_clouds(mapurl, destfname, p->static_clouds);
                        }
                        else if (!file_exists(destfname.c_str()))
                        {
                            download_file(mapurl, destfname);
                        }
                    }
                }
                catch (...) { ; }
            }

            if (p->orbit && p->orbit->center && createnew)
            {
                p->known_poles = p->known_poles || (p->obliquity && p->equinox);
                p->location = p->orbit->center->location;           // Copy the system center and local plane. The local position will auto-fill later.
                p->location.equatorial_plane.a = p->obliquity;
                p->location.equatorial_plane.v = Point(std::sin(p->equinox), 0, -std::cos(p->equinox));
                p->classify(p->is_in_con_HZ(), true, true);

            }

            if (p->orbit && p->orbit->center)
            {
                std::string oscname = std::string(p->orbit->center->name) + std::string(".") + std::string(p->name);
                if (p->orbit && p->orbit->center) p->orbit->read_osc_elements(oscname);
            }
            if (p->has_rotation_model()) p->timeofday();
            p->ensure_vegetation_color();
            p->sync_host_statistics();
        }
        catch (...)
        {
            continue;
        }
    }

    return result;
}

static std::string star_orbits_signature()
{
    std::ifstream source("catalogs/star_orbits.dat", std::ios::binary);
    if (!source) return {};
    uint64_t hash = 14695981039346656037ULL;
    char c;
    while (source.get(c))
    {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ULL;
    }
    // Version the parser behavior as well as its inputs, so old assumed poles are rebuilt.
    std::ifstream rotations("catalogs/StellarRotation/catalog.dat", std::ios::binary);
    while (rotations.get(c))
    {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ULL;
    }
    for (const char* filename : {"catalogs/stellar_systems.json", nearby_stellar_systems})
    {
        std::ifstream systems(filename, std::ios::binary);
        while (systems.get(c))
        {
            hash ^= static_cast<unsigned char>(c);
            hash *= 1099511628211ULL;
        }
    }
    return "rows1-" + std::to_string(hash);
}

static std::string baked_star_link_key(const json& key)
{
    if (key.is_string()) return key.get<std::string>();
    const int index = key.get<int>();
    return index < 0 ? std::string() : "N:" + std::to_string(index);
}

void alienorum::CatalogReader::write_condensed_star_cat_line(FILE *fp, Star *s)
{
    if (s->fictional_origin.is_object()) return;
    fputs(format_condensed_star_line(s).c_str(), fp);
}

std::string alienorum::CatalogReader::format_condensed_star_line(Star* s, bool extensions)
{
    // These one-based ranges match read_condensed_star_cat(); SC2 fixes the metadata tail too.
    std::string line(655, ' ');
    const auto put = [&](size_t first, size_t last, const std::string &value)
    {
        if (value.size() > last - first + 1)
            throw std::runtime_error("Star catalog field overflow at column " + std::to_string(first) + ": " + value);
        line.replace(first - 1, value.size(), value);
    };
    const auto number = [](double value, int precision = 4, bool scientific = true)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        if (scientific) out << std::scientific;
        else out << std::fixed;
        out << std::setprecision(precision) << value;
        return out.str();
    };
    const auto magnitude = [&](double value)
    {
        if (!std::isfinite(value) || fabs(value) >= 99) return std::string(value < 0 ? "-" : "+");
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::showpos << std::internal << std::setfill('0') << std::setw(6)
            << std::fixed << std::setprecision(2) << value;
        return out.str();
    };
    put(1, 14, s->catalog_number);
    put(16, 54, s->name);
    put(56, 65, s->RA_as_hms(0));
    put(67, 75, s->Decl_as_degms());
    put(77, 82, magnitude(s->apparent_magnitude));
    put(84, 98, s->spectral_type);
    // A default solar colour would become a measured colour on reload.
    if (s->is_bv_observed || s->BV_color || s->UB_color || s->spectral_type[0] ||
        s->temperature > 0 || s->absolute_magnitude < 99)
    {
        if (!s->BV_color && !s->is_bv_observed && s->WD.empty()) s->estimate_BV(s->estimate_temperature());
        if (!s->UB_color && s->WD.empty()) s->estimate_UB(s->estimate_temperature());
        put(100, 105, magnitude(s->BV_color));
        put(107, 112, magnitude(s->UB_color));
    }
    if (s->HD) put(114, 119, std::to_string(s->HD));
    if (s->HIP) put(121, 126, std::to_string(s->HIP));
    if (s->HR) put(128, 133, std::to_string(s->HR));
    if (s->SB9) put(135, 140, std::to_string(s->SB9));
    if (s->FlamsteedNo > 0) put(142, 144, std::to_string(s->FlamsteedNo));
    put(146, 152, s->Bayer);
    put(154, 168, s->Gliese);
    if (s->GouldNo > 0) put(170, 172, std::to_string(s->GouldNo));
    put(174, 176, s->Gouldcons);
    put(178, 188, number(s->proper_motion_RA));
    put(190, 200, number(s->proper_motion_decl));
    put(202, 212, number(s->radial_velocity));
    put(214, 224, number(s->parallax));
    put(226, 236, number(s->distance / light_year));
    estimate_catalog_absolute_magnitude(*s);
    put(238, 243, magnitude(s->absolute_magnitude));
    if (s->mass) put(245, 255, number(s->mass / solar_mass));
    if (s->volumetric_mean_radius) put(257, 267, number(s->volumetric_mean_radius / solar_radius));
    if (s->temperature) put(269, 274, std::to_string(static_cast<int>(s->temperature)));
    if (s->sidereal_rotational_period) put(276, 285, number(s->sidereal_rotational_period / oneday, 3, false));
    std::string_view parent_id;
    if (s->orbit)
    {
        const Orbit &orbit = *s->orbit;
        if (orbit.center) parent_id = static_cast<Star*>(orbit.center)->catalog_number;
        put(287, 300, std::string(parent_id));
        if (orbit.period) put(302, 313, number(orbit.period / oneday, 5));
        if (orbit.semimajor_axis) put(315, 326, number(orbit.semimajor_axis / AU, 5));
        if (orbit.eccentricity) put(328, 339, number(orbit.eccentricity, 5, false));
        const auto angle = [&](size_t first, size_t last, double radians)
        {
            if (radians) put(first, last, number(fmod(fmod(radians * fiftyseven, 360) + 360, 360), 4, false));
        };
        angle(341, 348, orbit.arg_periapsis);
        angle(350, 357, orbit.mean_anomaly);
        if (orbit.epoch && (orbit.mean_anomaly || fabs(orbit.epoch - J2000) > 0.001)) put(359, 372, number(orbit.epoch, orbit.epoch < 0 ? 7 : 8));
        angle(374, 381, orbit.heliocentric_inclination);
        angle(383, 390, orbit.heliocentric_node);
    }
    if (s->variability_period) put(392, 403, number(s->variability_period / oneday, 5));
    if (s->minmag) put(405, 410, magnitude(s->minmag));
    if (s->maxmag) put(412, 417, magnitude(s->maxmag));
    if (s->variability_period && s->epoch_max_brightness) put(419, 435, number(s->epoch_max_brightness, 4, false));
    if (s->variability_period && s->is_eclipsing_binary) put(437, 437, "E");
    if (s->Bonn_survey[0])
    {
        put(439, 440, std::string(s->Bonn_survey, 2));
        const int zone = s->Bonn_survey_declination;
        const bool south = zone < 0 || (zone == 0 && s->Bonn_survey_sign == '-');
        put(442, 445, std::string(south ? "-" : "+") + (zone ? std::to_string(abs(zone)) : "00"));
        put(447, 452, std::to_string(s->Bonn_survey_sequential));
    }
    if (s->has_custom_name) put(454, 454, "Y");
    put(456, 467, s->WD);
    put(469, 471, "SC2");
    put(473, 512, s->gaia_wd_name);
    put(514, 533, std::to_string(s->gaia_source_id));
    put(535, 552, number(s->gaia_g_magnitude, 10));
    put(554, 554, s->apparent_magnitude_estimated ? "1" : "0");
    put(556, 556, s->wd_color_valid ? "1" : "0");
    put(558, 560, std::to_string(s->wd_color_red));
    put(562, 564, std::to_string(s->wd_color_green));
    put(566, 568, std::to_string(s->wd_color_blue));
    const auto provenance_column = [extensions](const std::string& value)
    {
        if (extensions || value.size() <= 32) return value;
        size_t end = 32;
        while (end && (static_cast<unsigned char>(value[end]) & 0xc0) == 0x80) --end;
        return value.substr(0, end);
    };
    // User catalogs preserve complete provenance in their exact-state extension.
    put(570, 601, provenance_column(s->wd_color_source));
    put(603, 634, provenance_column(s->wd_temperature_source));
    put(636, 655, std::to_string(s->wd_color_revision));
    if (!extensions) return line;
    const auto link_key = [](const Star* object)
    {
        if (!object->catalog_number.empty()) return "I:" + object->catalog_number;
        if (cels && object->seqno >= 0 && object->seqno < MAX_CELOBJS && cels[object->seqno] == object)
            return "N:" + std::to_string(object->seqno);
        return "D:" + std::string(object->name);
    };
    std::ostringstream identity;
    if (*s->constellation) identity << " CON1 " << std::quoted(s->constellation);
    identity << " SID1 " << std::quoted(link_key(s));
    line += identity.str();
    if (s->stellar_abundances.is_object() && !s->stellar_abundances.empty())
    {
        std::ostringstream extra;
        extra << " CHEM1 " << std::quoted(s->stellar_abundances.dump());
        line += extra.str();
    }
    if (std::isfinite(s->metallicity))
    {
        const json measurement = json::array(
        {
            s->metallicity, s->metallicity_label(),
            std::isfinite(s->metallicity_error_upper) ? json(s->metallicity_error_upper) : json(nullptr),
            std::isfinite(s->metallicity_error_lower) ? json(s->metallicity_error_lower) : json(nullptr),
            s->metallicity_source
        });
        std::ostringstream extra;
        extra << " MET1 " << std::quoted(measurement.dump());
        line += extra.str();
    }
    if (s->stellar_rotation.is_object())
    {
        std::ostringstream extra;
        extra << " ROT1 " << std::quoted(s->stellar_rotation.dump());
        line += extra.str();
    }
    if (s->stellar_age.is_object())
    {
        std::ostringstream extra;
        extra << " AGE1 " << std::quoted(s->stellar_age.dump());
        line += extra.str();
    }
    if (s->stellar_parameters.is_object())
    {
        std::ostringstream extra;
        extra << " PAR1 " << std::quoted(s->stellar_parameters.dump());
        line += extra.str();
    }
    if (s->stellar_system.is_object())
    {
        std::ostringstream extra;
        extra << " SYS1 " << std::quoted(s->stellar_system.dump());
        line += extra.str();
    }
    if (s->orbit || s->multisys || s->known_poles || s->has_disk || s->rot_axis_known || s->stellar_rotation.is_object() ||
        s->lock_system_plane || s->lock_equatorial_plane)
    {
        const auto rotation = [](const Rotation& plane)
        {
            return json::array({plane.v.x, plane.v.y, plane.v.z, plane.a});
        };
        const int flags = (s->known_poles ? 1 : 0) | (s->lock_system_plane ? 2 : 0) |
            (s->lock_equatorial_plane ? 4 : 0) | (s->has_disk ? 8 : 0) |
            (s->rot_axis_known ? 16 : 0) | (s->distance_known ? 32 : 0) |
            (s->orbit && s->orbit->heliocentric_inclination_assumed ? 64 : 0) |
            (s->orbit && s->orbit->heliocentric_node_assumed ? 128 : 0);
        // Positional extension: identity, center, component, flags, three rotations,
        // spin angles, disk geometry, observer-frame spin, period, and full elements.
        json state = json::array({link_key(s), s->orbit && s->orbit->center ? link_key(static_cast<Star*>(s->orbit->center)) : std::string(),
            static_cast<int>(s->get_component()), flags, rotation(s->location.local_system_plane),
            rotation(s->location.orbital_plane), rotation(s->location.equatorial_plane),
            s->obliquity, s->equinox, s->disk_heliocen_inclination, s->disk_heliocen_node,
            s->disk_inner_edge_sma, s->rot_heliocen_incl, s->rot_heliocen_node,
            s->sidereal_rotational_period, nullptr, s->orbit && !s->orbit->center ? s->orbit->center_name : std::string()});
        if (s->orbit)
        {
            state[15] = json::array({s->orbit->period, s->orbit->semimajor_axis,
                s->orbit->eccentricity, s->orbit->arg_periapsis, s->orbit->mean_anomaly,
                s->orbit->epoch, s->orbit->heliocentric_inclination, s->orbit->heliocentric_node,
                s->orbit->inclination, s->orbit->ascending_node});
            if (s->orbit->photocentric_semimajor_axis) state[15].push_back(s->orbit->photocentric_semimajor_axis);
        }
        else if (Star* primary = catalog_id_primary(*s); primary != s)
        {
            state.push_back(link_key(primary));
        }
        std::ostringstream extra;
        extra << " ORB1 " << std::quoted(state.dump());
        line += extra.str();
    }
    {
        const json position = json::array({s->right_ascension, s->declination, s->epoch, s->distance_known});
        std::ostringstream extra;
        extra << " AST1 " << std::quoted(position.dump());
        line += extra.str();
    }
    if (!s->catalog_aliases.empty())
    {
        std::ostringstream aliases;
        aliases << " ALS1";
        for (const auto &alias : s->catalog_aliases) aliases << ' ' << std::quoted(alias);
        line += aliases.str();
    }
    line += '\n';
    return line;
}

static void reconcile_catalog_star_copies()
{
    const auto identities = verified_duplicate_stars();
    if (identities.empty()) return;
    std::map<std::string, std::vector<Star*>, std::less<>> matches;
    for (const auto& [alias, canonical] : identities)
    {
        matches.try_emplace(alias);
        matches.try_emplace(canonical);
    }

    std::unordered_set<CelestialObject*> referenced;
    for (int index = 0; cels[index]; ++index)
    {
        auto* object = cels[index];
        if (object->deleted) continue;
        if (object->orbit && object->orbit->center) referenced.insert(object->orbit->center);
        if (object->cenobj && object->cenobj != object) referenced.insert(object->cenobj);
        if (object->typeclass() != class_star) continue;
        auto* star = static_cast<Star*>(object);
        const auto match = matches.find(star->name);
        if (match != matches.end()) match->second.push_back(star);
        for (const auto* designation : {&star->WD, &star->gaia_wd_name})
        {
            if (designation->empty() || *designation == star->name) continue;
            const auto match = matches.find(*designation);
            if (match != matches.end()) match->second.push_back(star);
        }
    }
    std::map<Star*, Star*> candidate_group_members;
    for (const auto& [alias, canonical] : identities)
    {
        const auto& copies = matches.at(alias);
        const auto& originals = matches.at(canonical);
        if (copies.size() != 1 || originals.size() != 1) continue;
        auto* copy = copies.front();
        auto* original = originals.front();
        if (!copy->multisys || !original->multisys || copy->multisys == original->multisys ||
            copy->get_component() != original->get_component() || copy->HD || copy->HIP || copy->HR ||
            copy->gaia_source_id || copy->deleted || original->deleted ||
            copy->user_added || copy->user_edited || original->user_added || original->user_edited) continue;
        candidate_group_members.emplace(copy, original);
    }

    std::set<Star*> duplicate_group_members;
    for (const auto& [copy, original] : candidate_group_members)
    {
        bool complete = true;
        for (char slot = 'A'; slot <= 'Z'; ++slot)
        {
            auto* member = copy->multisys->get_member(slot);
            if (!member) continue;
            const auto counterpart = candidate_group_members.find(member);
            if (counterpart == candidate_group_members.end() ||
                counterpart->second != original->multisys->get_member(slot))
            {
                complete = false;
                break;
            }
        }
        if (complete) duplicate_group_members.insert(copy);
    }
    for (const auto& identity : identities)
    {
        const auto& copies = matches.at(identity.first);
        const auto& originals = matches.at(identity.second);
        if (copies.empty() && originals.size() == 1 && !originals.front()->deleted)
        {
            // Register verified aliases before the exoplanet pass can create another host.
            originals.front()->add_catalog_alias(identity.first);
            continue;
        }
        if (copies.size() != 1 || originals.size() > 1) continue;
        auto* copy = copies.front();
        if (copy->deleted || copy->user_added || copy->user_edited) continue;
        if (originals.empty() || originals.front() == copy)
        {
            if (identity.second.size() >= sizeof(copy->name)) continue;
            const std::string wd = wd_identifier_key(identity.second);
            if (!wd.empty())
            {
                std::string& designation = wd.compare(0, 3, "WDJ") == 0 ? copy->gaia_wd_name : copy->WD;
                if (!wd_candidate(copy) || (!designation.empty() && wd_identifier_key(designation) != wd)) continue;
                designation = wd;
            }
            copy->add_catalog_alias(copy->name);
            std::strcpy(copy->name, identity.second.c_str());
            copy->namelen = identity.second.size();
            copy->origname = copy->name;
            continue;
        }
        auto* original = originals.front();
        if (original->deleted || original->user_added || original->user_edited ||
            copy->HD || copy->HIP || copy->HR || copy->gaia_source_id) continue;
        if (duplicate_group_members.count(copy) && candidate_group_members.at(copy) == original)
        {
            // Keep the canonical group's authorship and orbital hierarchy.
            copy->multisys->remove_member(copy);
            for (int index = 0; cels[index]; ++index)
            {
                auto* object = cels[index];
                if (object->cenobj == copy) object->cenobj = original;
                if (object->orbit && object->orbit->center == copy) object->orbit->center = original;
            }
        }
        else if (copy->orbit || copy->multisys || referenced.count(copy))
        {
            // A verified resolved component can replace the old combined-light entry.
            const char slot = copy->get_component();
            if (!copy->orbit || !copy->multisys || slot < 'B' || original->orbit || original->multisys ||
                !brown_catalog_component(*original)) continue;
            original->stellar_parameters["combined_component"] = {{"name", copy->name},
                {"mass_solar", copy->mass / solar_mass}, {"temperature_k", copy->temperature},
                {"absolute_visual_magnitude", copy->absolute_magnitude}};
            original->orbit = copy->orbit;
            copy->orbit = nullptr;
            original->location = copy->location;
            original->cenobj = copy->cenobj;
            original->origcenname = copy->origcenname;
            copy->multisys->add_member(original, slot);
            copy->multisys = nullptr;
            for (int index = 0; cels[index]; ++index)
            {
                auto* object = cels[index];
                if (object->cenobj == copy) object->cenobj = original;
                if (object->orbit && object->orbit->center == copy) object->orbit->center = original;
            }
        }
        for (const auto& alias : copy->catalog_aliases) original->add_catalog_alias(alias);
        for (const auto& alias : {std::string(copy->name), copy->origname, std::string(copy->Gliese), copy->WD, copy->gaia_wd_name})
            original->add_catalog_alias(alias);
        if (!original->Gliese[0] && copy->Gliese[0])
            snprintf(original->Gliese, sizeof(original->Gliese), "%s", copy->Gliese);
        copy->deleted = true;
    }
}

void alienorum::reconcile_catalog_companion_photometry(Star& star)
{
    if (star.deleted || star.fictional_origin.is_object() || !star.orbit || !star.orbit->center ||
        star.orbit->center->typeclass() != class_star || !std::isfinite(star.apparent_magnitude) ||
        star.apparent_magnitude < -40 || star.apparent_magnitude >= 99) return;

    const CelestialObject* root = star.orbit->center;
    for (int depth = 0; root && depth < 64; ++depth)
    {
        if (root == &star) return;
        const auto* parent = root->orbit ? root->orbit->center : nullptr;
        if (!parent || parent->typeclass() != class_star)
        {
            // Anchor intrinsic brightness to the fixed distance of the system.
            if (std::isfinite(root->distance) && root->distance > 0)
                star.absolute_magnitude = star.apparent_magnitude - 5.0 * log10(root->distance / (10 * parsec));
            return;
        }
        root = parent;
    }
}

// During a source rebuild, an earlier release may be retained alongside the
// inputs as soles_alienorum.dat.previous. Its Gaia G measurements
// are absent from the astrometry tables. Never import its component graph.
static void recover_published_star_fields()
{
    std::ifstream previous("catalogs/soles_alienorum.dat.previous");
    if (!previous) return;
    std::unordered_map<std::string, Star*> names;
    std::unordered_map<uint32_t, Star*> hips, henry_draper;
    const auto unique = [](auto& index, const auto& key, Star* star)
    {
        auto [it, inserted] = index.emplace(key, star);
        if (!inserted) it->second = nullptr;
    };
    for (int i = 0; cels[i]; ++i)
    {
        if (cels[i]->deleted || cels[i]->typeclass() != class_star) continue;
        auto* star = static_cast<Star*>(cels[i]);
        if (star->HIP) unique(hips, star->HIP, star);
        if (star->HD) unique(henry_draper, star->HD, star);
        if (*star->name) unique(names, std::string(star->name), star);
    }
    for (std::string row; std::getline(previous, row);)
    {
        if (row.size() < 655 || row[0] == '#' || row.compare(468, 3, "SC2")) continue;
        const uint32_t hip = std::atoi(row.substr(120, 6).c_str());
        const uint32_t hd = std::atoi(row.substr(113, 6).c_str());
        auto* star = hip && hips.count(hip) ? hips.at(hip) : nullptr;
        if (!star && !hip && hd && henry_draper.count(hd)) star = henry_draper.at(hd);
        if (!star)
        {
            const auto match = names.find(trim(row.substr(15, 39)));
            if (match == names.end() || !match->second) continue;
            star = match->second;
            if ((hip && star->HIP != hip) || (hd && star->HD != hd)) continue;
        }
        const auto gaia = std::strtoull(row.substr(513, 20).c_str(), nullptr, 10);
        if (gaia && (!star->gaia_source_id || star->gaia_source_id == gaia))
        {
            // A census magnitude without a source ID may belong to a nearby
            // component. Prefer the measured G paired with this Gaia identity.
            const bool paired = star->gaia_source_id == gaia;
            star->gaia_source_id = gaia;
            double magnitude;
            if ((!paired || star->gaia_g_magnitude >= 99) && parse_numeric_value(row.substr(534, 18), magnitude) &&
                std::abs(magnitude) < 99) star->gaia_g_magnitude = magnitude;
        }
        if (!star->stellar_parameters.contains("pastel_temperature"))
        {
            const auto pos = row.find(" PAR1 ", 655);
            std::string encoded;
            if (pos == std::string::npos || !(std::istringstream(row.substr(pos + 6)) >> std::quoted(encoded))) continue;
            const auto parameters = json::parse(encoded, nullptr, false);
            const int kelvin = std::atoi(row.substr(268, 6).c_str());
            if (kelvin > 0 && parameters.contains("pastel_temperature"))
            {
                star->temperature = kelvin;
                star->stellar_parameters["pastel_temperature"] = parameters.at("pastel_temperature");
            }
        }
    }
}

// Number the complete output before resolving any links, including forward references.
static std::vector<Star*> numbered_catalog_rows()
{
    std::vector<Star*> rows;
    for (int index = 0; cels[index]; ++index)
    {
        auto* object = cels[index];
        if (object->deleted || object->typeclass() != class_star || static_cast<Star*>(object)->fictional_origin.is_object()) continue;
        auto* star = static_cast<Star*>(object);
        rows.push_back(star);
        star->catalog_number = std::to_string(rows.size());
    }
    return rows;
}

int alienorum::CatalogReader::write_condensed_star_cat(ConsBins cb)
{
    load_brown_dwarf_supplement();
    finalize_brown_catalog();
    reconcile_catalog_star_copies();
    recover_published_star_fields();
    const auto rows = numbered_catalog_rows();
    std::string path = get_condensed_starcat_name();
    FILE *fp = fopen(path.c_str(), "w");
    if (fp)
    {
        fprintf(fp, "# ORBITS1 %s\n", star_orbits_signature().c_str());
        fprintf(fp, "# ROWS1\n");
        const auto brown_signature = brown_dwarf_catalog_signature();
        if (!brown_signature.empty()) fprintf(fp, "# BROWN20PC1 %s\n", brown_signature.c_str());
        for (auto* star : rows) write_condensed_star_cat_line(fp, star);
        fclose(fp);

        #ifndef _WIN32
        // TODO: This command will only execute on Linux - maybe not a problem if only the author ever issues new internal catalogs.
        if (system("gzip -n -f -k catalogs/soles_alienorum.dat") != 0)
            std::cerr << "Could not compress the condensed star catalog." << std::endl;
        #endif
    }

    return fp ? static_cast<int>(rows.size()) : 0;
}

// With unchanged orbital sources, migrate only the link fields. Re-serializing
// runtime estimates here would turn default rotation periods into observations.
static bool migrate_catalog_row(std::istream& input, FILE* output, const Star& star)
{
    std::string line;
    while (std::getline(input, line) && !line.empty() && line.front() == '#') {}
    if (line.size() < 655 || trim(line.substr(15, 39)) != star.name) return false;
    erase_extended_catalog_ids(line);
    std::string number = star.catalog_number;
    number.resize(14, ' ');
    line.replace(0, 14, number);
    std::string parent;
    if (star.orbit && star.orbit->center && star.orbit->center->typeclass() == class_star)
        parent = static_cast<Star*>(star.orbit->center)->catalog_number;
    parent.resize(14, ' ');
    line.replace(286, 14, parent);
    const auto orbit = line.find(" ORB1 ", 655);
    if (orbit != std::string::npos)
    {
        std::istringstream in(line.substr(orbit + 6));
        std::string encoded;
        if (!(in >> std::quoted(encoded))) return false;
        auto state = json::parse(encoded);
        if (state.size() > 16 && state.at(1) != "")
        {
            state[16] = "";
            std::ostringstream out;
            out << std::quoted(state.dump());
            line.replace(orbit + 6, static_cast<size_t>(in.tellg()), out.str());
        }
    }
    if (*star.constellation) line.insert(655, " CON1 " + std::string(star.constellation));
    return fprintf(output, "%s\n", line.c_str()) >= 0;
}

bool alienorum::CatalogReader::bake_condensed_star_orbits()
{
    const std::string signature = star_orbits_signature();
    if (signature.empty() || abort_load) return false;
    const std::string path = get_condensed_starcat_name();
    const std::string temporary = path + ".tmp";
    FILE* fp = fopen(temporary.c_str(), "wb");
    if (!fp) return false;
    try
    {
        fprintf(fp, "# ORBITS1 %s\n", signature.c_str());
        fprintf(fp, "# ROWS1\n");
        if (condensed_brown_dwarfs_loaded)
            fprintf(fp, "# BROWN20PC1 %s\n", brown_dwarf_catalog_signature().c_str());
        std::ifstream previous(path);
        std::string header;
        const bool migrate = std::getline(previous, header) &&
            header == "# ORBITS1 systems7-" + signature.substr(signature.find('-') + 1);
        for (auto* star : numbered_catalog_rows())
        {
            if (!migrate) write_condensed_star_cat_line(fp, star);
            else if (!migrate_catalog_row(previous, fp, *star))
                throw std::runtime_error("Catalog row mismatch at " + star->catalog_number);
        }
        if (migrate && std::getline(previous, header))
            throw std::runtime_error("Unmatched rows in previous catalog");
    }
    catch (...)
    {
        fclose(fp);
        fs::remove(temporary);
        throw;
    }
    const bool failed = ferror(fp);
    const int closed = fclose(fp);
    if (failed || closed != 0 || abort_load)
    {
        fs::remove(temporary);
        return false;
    }
    std::error_code error;
    fs::rename(temporary, path, error);
#ifdef _WIN32
    if (error)
    {
        fs::copy_file(temporary, path, fs::copy_options::overwrite_existing, error);
        if (!error) fs::remove(temporary);
    }
#endif
    if (error) return false;
    condensed_star_orbits_loaded = true;
    return true;
}

static std::string pastel_identity(std::string name)
{
    name = trim(name);
    if (name.compare(0, 3, "V* ") == 0) name.erase(0, 3);
    else if (name.compare(0, 2, "* ") == 0) name.erase(0, 2);
    std::string key;
    for (unsigned char ch : name)
        if (std::isalnum(ch) || ch == '+' || ch == '-') key += static_cast<char>(std::tolower(ch));
    if (key.compare(0, 3, "alp") == 0 && key.size() == 6) key.replace(0, 3, "alf");
    if (key.compare(0, 2, "gl") == 0 && key.size() > 2 && std::isdigit(static_cast<unsigned char>(key[2])))
        key[1] = 'j';
    return key;
}

size_t alienorum::CatalogReader::read_PASTEL_catalog()
{
    std::ifstream input("catalogs/PASTEL/pastel.dat");
    pastel_entries.clear();
    size_t count = 0;
    for (std::string row; std::getline(input, row);)
    {
        if (row.size() < 205 || row.front() == '#') continue;
        const auto key = pastel_identity(row.substr(0, 33));
        const auto reference = trim(row.substr(204, 19));
        double kelvin = 0, error = 0;
        if (key.empty() || reference.empty() || !parse_numeric_value(row.substr(140, 5), kelvin) ||
            !std::isfinite(kelvin) || kelvin <= 0)
            continue;
        if (!parse_numeric_value(row.substr(146, 5), error) || !std::isfinite(error) || error < 0)
            error = 0;
        pastel_entries[key].push_back({static_cast<int>(kelvin), static_cast<int>(error), reference});
        ++count;
    }
    return count;
}

std::optional<alienorum::CatalogReader::PastelEstimate> alienorum::CatalogReader::find_pastel_temperature(
    const std::vector<std::string>& aliases) const
{
    std::map<std::string, const PastelMeasurement*> by_publication;
    for (const auto& alias : aliases)
    {
        const auto entry = pastel_entries.find(pastel_identity(alias));
        if (entry == pastel_entries.end()) continue;
        for (const auto& measure : entry->second)
        {
            auto [existing, inserted] = by_publication.emplace(measure.reference, &measure);
            if (!inserted && measure.error > 0 &&
                (!existing->second->error || measure.error < existing->second->error))
                existing->second = &measure;
        }
    }
    if (by_publication.empty()) return std::nullopt;
    std::vector<const PastelMeasurement*> measurements;
    for (const auto& [reference, measurement] : by_publication)
        measurements.push_back(measurement);
    std::sort(measurements.begin(), measurements.end(), [](const auto* a, const auto* b)
    {
        if (a->kelvin != b->kelvin) return a->kelvin < b->kelvin;
        return a->reference > b->reference;
    });
    const auto& representative = *measurements[measurements.size() / 2];
    return PastelEstimate{representative,
        std::min(measurements.front()->kelvin, representative.kelvin - representative.error),
        std::max(measurements.back()->kelvin, representative.kelvin + representative.error),
        measurements.size()};
}

char alienorum::CatalogReader::spectral_catalog_color(char spectral_class)
{
    switch (spectral_class)
    {
        case 'O': case 'B': return 'b';
        case 'A': return 'c';
        case 'F': return 'w';
        case 'G': return 'y';
        case 'K': return 'o';
        case 'M': return 'r';
        case 'L': case 'T': case 'Y': return 'p';
        default: return 0;
    }
}

char alienorum::CatalogReader::stellar_catalog_color(char spectral_class, int lower, int upper, char fallback)
{
    const char spectral = spectral_catalog_color(spectral_class);
    if (spectral == 'p') return spectral;
    if (lower > 0 && get_color_code_from_temp(lower) == get_color_code_from_temp(upper))
        return get_color_code_from_temp(lower);
    return spectral ? spectral : lower > 0 ? get_color_code_from_temp((lower + upper) / 2.0) : fallback;
}

int alienorum::CatalogReader::apply_pastel_temperatures(CelestialObject** objects)
{
    if (!objects || (pastel_entries.empty() && !read_PASTEL_catalog())) return 0;
    int updated = 0;
    for (int index = 1; objects[index] && !abort_load; ++index)
    {
        if (objects[index]->deleted || objects[index]->typeclass() != class_star) continue;
        auto& star = *static_cast<Star*>(objects[index]);
        std::vector<std::string> aliases = {star.name};
        if (star.get_component() <= 'A')
        {
            aliases.insert(aliases.end(), star.catalog_aliases.begin(), star.catalog_aliases.end());
            aliases.emplace_back(star.Bayer);
            aliases.emplace_back(star.Gliese);
            if (star.HD) aliases.emplace_back("HD " + std::to_string(star.HD));
            if (star.HIP) aliases.emplace_back("HIP " + std::to_string(star.HIP));
            if (star.HR) aliases.emplace_back("HR " + std::to_string(star.HR));
        }
        const auto measured = find_pastel_temperature(aliases);
        if (!measured) continue;
        star.temperature = measured->representative.kelvin;
        star.stellar_parameters["pastel_temperature"] =
        {
            {"reference", measured->representative.reference}, {"uncertainty_k", measured->representative.error},
            {"lower_k", measured->lower}, {"upper_k", measured->upper}, {"publications", measured->publications}
        };
        ++updated;
    }
    return updated;
}

int alienorum::CatalogReader::apply_gaia_astrometry(CelestialObject** cels)
{
    if (!cels)
    {
        return 0;
    }

    std::string path = "catalogs" _FILESLASH "GAIA" _FILESLASH "catalog.dat";
    std::string gzpath = "catalogs" _FILESLASH "GAIA" _FILESLASH "catalog.dat.gz";

    if (!file_exists(path.c_str()))
    {
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
        }
        else if (file_exists(("catalogs" _FILESLASH "GAIA" _FILESLASH "hgca_edr3.dat.gz")))
        {
            extract_archive("catalogs" _FILESLASH "GAIA" _FILESLASH "hgca_edr3.dat.gz");
        }
    }

    if (!file_exists(path.c_str()))
    {
        path = "catalogs" _FILESLASH "GAIA" _FILESLASH "hgca_edr3.dat";
    }

    struct GaiaAstRecord
    {
        uint64_t source_id = 0;
        float plx_mas = 0.0f;
        float pm_ra = 0.0f;
        float pm_dec = 0.0f;
        float rv_kms = 0.0f;
        bool has_rv = false;
        bool valid = false;
    };

    std::vector<GaiaAstRecord> gaia_table(MAX_HIP + 1);

    // Brandt's pinned HGCA vEDR3 FITS release has a primary header and a
    // three-block BINTABLE header. Columns 1–11 use big-endian J,K,D,D,E,E,8A,E,E,E,E.
    const bool binary = !file_exists(path.c_str());
    if (binary) path = "catalogs/GAIA/HGCA_vEDR3.fits";
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp)
    {
        std::cerr << "Gaia astrometry catalog unavailable (" << path << ")." << std::endl;
        return 0;
    }
    if (binary)
    {
        char header[4 * 2880];
        unsigned char row[172];
        if (fread(header, 1, sizeof(header), fp) != sizeof(header) ||
            std::string_view(header + 2880, sizeof(header) - 2880).find("NAXIS1  =                  172") == std::string_view::npos ||
            std::string_view(header + 2880, sizeof(header) - 2880).find("NAXIS2  =               115346") == std::string_view::npos)
        {
            fclose(fp);
            std::cerr << "Unexpected HGCA vEDR3 table layout." << std::endl;
            return 0;
        }
        const auto integer = [&](int offset, int bytes)
        {
            uint64_t value = 0;
            for (int i = 0; i < bytes; ++i) value = (value << 8) | row[offset + i];
            return value;
        };
        const auto real = [&](int offset)
        {
            const uint32_t bits = integer(offset, 4);
            float value;
            memcpy(&value, &bits, sizeof(value));
            return value;
        };
        for (int i = 0; i < 115346; ++i)
        {
            if (fread(row, 1, sizeof(row), fp) != sizeof(row))
            {
                fclose(fp);
                std::cerr << "Incomplete HGCA vEDR3 table." << std::endl;
                return 0;
            }
            const auto hip = integer(0, 4);
            if (!hip || hip > MAX_HIP || !(real(44) > 0)) continue;
            auto& record = gaia_table[hip];
            record.source_id = integer(4, 8);
            record.plx_mas = real(44);
            record.pm_ra = real(52);
            record.pm_dec = real(56);
            record.rv_kms = real(28);
            record.has_rv = std::isfinite(record.rv_kms);
            record.valid = true;
        }
    }

    char buffer[1024];
    while (!binary && fgets(buffer, sizeof(buffer), fp))
    {
        if (buffer[0] == '#' || buffer[0] == '\n' || buffer[0] == '\r')
        {
            continue;
        }

        char* token = buffer;
        char* next = nullptr;
        int field_idx = 0;
        int hip = 0;
        uint64_t src_id = 0;
        float plx = 0.0f;
        float pmra = 0.0f;
        float pmde = 0.0f;
        float rv = 0.0f;
        bool has_rv_val = false;

        while (token && *token)
        {
            next = strchr(token, '|');
            if (next)
            {
                *next = '\0';
                next++;
            }

            while (*token == ' ' || *token == '\t')
            {
                token++;
            }
            int len = strlen(token);
            while (len > 0 && (token[len - 1] == ' ' || token[len - 1] == '\t' || token[len - 1] == '\n' || token[len - 1] == '\r'))
            {
                token[--len] = '\0';
            }

            if (field_idx == 0)
            {
                hip = atoi(token);
            }
            else if (field_idx == 1)
            {
                if (len > 0)
                {
                    src_id = strtoull(token, nullptr, 10);
                }
            }
            else if (field_idx == 4)
            {
                if (len > 0)
                {
                    rv = (float)atof(token);
                    has_rv_val = true;
                }
            }
            else if (field_idx == 7)
            {
                if (len > 0)
                {
                    plx = (float)atof(token);
                }
            }
            else if (field_idx == 9)
            {
                if (len > 0)
                {
                    pmra = (float)atof(token);
                }
            }
            else if (field_idx == 10)
            {
                if (len > 0)
                {
                    pmde = (float)atof(token);
                }
                break;
            }

            field_idx++;
            token = next;
        }

        if (hip > 0 && hip <= MAX_HIP && plx > 0.0f)
        {
            gaia_table[hip].source_id = src_id;
            gaia_table[hip].plx_mas = plx;
            gaia_table[hip].pm_ra = pmra;
            gaia_table[hip].pm_dec = pmde;
            gaia_table[hip].rv_kms = rv;
            gaia_table[hip].has_rv = has_rv_val;
            gaia_table[hip].valid = true;
        }
    }
    fclose(fp);

    int updated_count = 0;
    int reclassified_count = 0;

    for (int i = 0; cels[i]; i++)
    {
        if (cels[i]->typeclass() != class_star)
        {
            continue;
        }

        Star* s = (Star*)cels[i];
        if (s->stellar_system.is_object() || s->HIP <= 0 || s->HIP > MAX_HIP || !gaia_table[s->HIP].valid)
        {
            continue;
        }

        const auto& rec = gaia_table[s->HIP];
        double plx_mas = rec.plx_mas;
        if (plx_mas <= 0.0)
        {
            continue;
        }

        double new_dist_pc = 1000.0 / plx_mas;
        s->parallax = (plx_mas / 1000.0) / 3600.0 * fiftyseventh;
        s->distance = new_dist_pc * parsec;
        s->distance_known = true;

        if (rec.pm_ra != 0.0f || rec.pm_dec != 0.0f)
        {
            s->proper_motion_RA = (rec.pm_ra / 1000.0) / 3600.0 / oneyear * fiftyseventh
                / std::max(1e-12, cos(s->declination));
            s->proper_motion_decl = (rec.pm_dec / 1000.0) / 3600.0 / oneyear * fiftyseventh;
        }

        if (rec.has_rv && s->radial_velocity == 0)
        {
            s->radial_velocity = rec.rv_kms * 1000.0;
        }

        s->update_location(simnow);

        double intrinsic_brightness = pow(magnbase, -s->apparent_magnitude) * pow(fmax(AU, s->distance) / parsec / 10.0, 2);
        s->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;

        if (s->is_main_sequence() && !s->is_hot_ob_star())
        {
            const double exp_mag = s->expected_main_sequence_absmag();

            bool is_verified_dwarf = (s->volumetric_mean_radius > 0 && s->volumetric_mean_radius < 1.2 * solar_radius)
                                  || (s->mass > 0 && s->mass < 0.6 * solar_mass)
                                  || (s->spectral_type[0] == 'M')
                                  || (s->spectral_type[0] == 'd' && s->spectral_type[1] == 'M');

            if (!is_verified_dwarf && std::isfinite(exp_mag) && exp_mag < 1e28
                && (exp_mag - s->absolute_magnitude >= 1.5))
            {
                const char* new_class = "IV";
                if (s->absolute_magnitude <= -5.0)
                {
                    new_class = "I";
                }
                else if (s->absolute_magnitude <= 0.0)
                {
                    new_class = "II";
                }
                else if (s->absolute_magnitude <= 2.5)
                {
                    new_class = "III";
                }

                for (int k = 0; s->spectral_type[k]; k++)
                {
                    if (s->spectral_type[k] == 'V')
                    {
                        bool prev_I = (k > 0 && s->spectral_type[k - 1] == 'I');
                        bool next_I = (s->spectral_type[k + 1] == 'I');
                        if (!prev_I && !next_I)
                        {
                            char remainder[32] = {0};
                            strncpy(remainder, &s->spectral_type[k + 1], sizeof(remainder) - 1);
                            s->spectral_type[k] = '\0';
                            std::string new_sp = std::string(s->spectral_type) + new_class + remainder;
                            strncpy(s->spectral_type, new_sp.c_str(), sizeof(s->spectral_type) - 1);
                            s->spectral_type[sizeof(s->spectral_type) - 1] = '\0';
                            reclassified_count++;
                            break;
                        }
                    }
                }

                double T = s->estimate_temperature();
                if (T > 0)
                {
                    double lum = pow(magnbase, -(s->absolute_magnitude - 4.83));
                    s->volumetric_mean_radius = sqrt(lum) * pow(sun_temp / T, 2.0) * solar_radius;
                }
            }
        }

        if (s->multisys)
        {
            for (char c = 'B'; c <= 'Z'; c++)
            {
                Star* B = s->multisys->get_member(c);
                if (B && B != s)
                {
                    B->distance = s->distance;
                    B->distance_known = true;
                    B->parallax = s->parallax;
                    B->update_location(simnow);
                    if (std::isfinite(B->apparent_magnitude)
                        && B->apparent_magnitude >= -40 && B->apparent_magnitude < 99)
                    {
                        double b_intrinsic = pow(magnbase, -B->apparent_magnitude) * pow(fmax(AU, B->distance) / parsec / 10.0, 2);
                        B->absolute_magnitude = -log(b_intrinsic) * invlogmagnbase;
                    }
                }
            }
        }

        updated_count++;
    }

    std::cout << "Applied Gaia DR3 astrometry: updated " << updated_count
              << " star distances, corrected " << reclassified_count
              << " spectral luminosity classes." << std::endl;

    return updated_count;
}

std::string alienorum::CatalogReader::get_condensed_starcat_name()
{
    return "catalogs" _FILESLASH "soles_alienorum.dat";
}

struct StellarAstrometryOverrides
{
    std::map<std::string, double> parallaxes;
    std::set<std::string> spurious;
};

static StellarAstrometryOverrides read_stellar_astrometry_overrides()
{
    StellarAstrometryOverrides values;
    std::ifstream input("starname.dat");
    constexpr std::string_view prefix = "#@parallax ";
    constexpr std::string_view spurious_prefix = "#@spurious ";
    for (std::string line; std::getline(input, line);)
    {
        if (line.compare(0, spurious_prefix.size(), spurious_prefix) == 0)
        {
            values.spurious.insert(stellar_alias_key(line.substr(spurious_prefix.size())));
            continue;
        }
        if (line.compare(0, prefix.size(), prefix) != 0) continue;
        const auto separator = line.find('|', prefix.size());
        if (separator == std::string::npos) continue;
        double milliarcseconds = 0;
        if (!parse_numeric_value(trim(line.substr(separator + 1).c_str()), milliarcseconds) ||
            !std::isfinite(milliarcseconds) || milliarcseconds <= 0) continue;
        const auto identity = stellar_alias_key(line.substr(prefix.size(), separator - prefix.size()));
        if (!identity.empty()) values.parallaxes.emplace(identity, milliarcseconds);
    }
    return values;
}

static void apply_stellar_astrometry_override(Star& object, const StellarAstrometryOverrides& overrides)
{
    const auto hip = object.HIP > 0 ? "HIP" + std::to_string(object.HIP) : "";
    const auto designation = stellar_alias_key(object.name);
    if (overrides.spurious.count(hip) || overrides.spurious.count(designation))
    {
        object.deleted = true;
        return;
    }
    const auto& values = overrides.parallaxes;
    if (values.empty()) return;
    auto found = values.find(hip);
    if (found == values.end()) found = values.find(stellar_alias_key(object.Gliese));
    if (found == values.end()) found = values.find(designation);
    if (found == values.end()) return;
    const double parallax_mas = found->second;
    const double distance = 1000 * parsec / parallax_mas;
    if (object.distance > 0 && std::isfinite(object.distance) &&
        std::isfinite(object.absolute_magnitude) && std::abs(object.absolute_magnitude) < 99)
        object.absolute_magnitude -= 5 * std::log10(distance / object.distance);
    object.parallax = parallax_mas * fiftyseventh / 3600000;
    object.distance = distance;
    object.distance_known = true;
}

static int load_nearby_catalog_components(const std::vector<Star*>& catalog_stars)
{
    std::ifstream input("catalogs/nearby_components.json");
    if (!input) return 0;
    const auto data = json::parse(input, nullptr, false);
    if (!data.is_object() || !data.contains("systems") || !data["systems"].is_object()) return 0;

    std::map<std::string, std::set<Star*>> names;
    for (auto* star : catalog_stars)
    {
        if (star->deleted) continue;
        const auto add = [&](const std::string& id)
        {
            if (!id.empty()) names[stellar_alias_key(id)].insert(star);
        };
        add(star->name);
        add(star->Gliese);
        if (star->HD) add("HD " + std::to_string(star->HD));
        if (star->HIP) add("HIP " + std::to_string(star->HIP));
        for (const auto& alias : star->catalog_aliases) add(alias);
    }
    int added = 0;
    for (const auto& [system, records] : data["systems"].items())
    {
        if (!records.is_array() || records.size() < 2) continue;
        const std::string system_key = stellar_alias_key(system);
        std::map<std::string, unsigned> alias_frequency;
        for (const auto& record : records)
        {
            std::set<std::string> aliases;
            for (const auto& alias : record.at("aliases"))
                aliases.insert(stellar_alias_key(alias.get<std::string>()));
            for (const auto& alias : aliases) ++alias_frequency[alias];
        }
        const auto matching = [&](const json& record)
        {
            const auto exact = names.find(stellar_alias_key(record.at("id").get<std::string>()));
            if (exact != names.end()) return exact->second;
            std::set<Star*> candidates;
            for (const auto& alias : record.at("aliases"))
            {
                const auto key = stellar_alias_key(alias.get<std::string>());
                const auto found = names.find(key);
                if (alias_frequency.at(key) == 1 && found != names.end())
                    candidates.insert(found->second.begin(), found->second.end());
            }
            return candidates;
        };
        const auto primary = matching(records.front());
        if (primary.size() > 1) continue;
        std::set<Star*> combined;
        for (auto it = names.lower_bound(system_key); it != names.end()
            && it->first.compare(0, system_key.size(), system_key) == 0; ++it)
        {
            const auto components = it->first.substr(system_key.size());
            if (components.empty() || (components.size() > 1 && components.front() == 'A'
                && components.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos))
                combined.insert(it->second.begin(), it->second.end());
        }
        if (primary.empty() && combined.size() != 1) continue;
        Star* anchor = primary.empty() ? *combined.begin() : *primary.begin();
        // Combined-light records can coexist with separate components. Preserve an
        // ambiguous group until its duplicate identities can be cross-matched.
        if (!combined.empty() && (combined.size() != 1 || *combined.begin() != anchor)) continue;
        for (size_t i = 1; i < records.size(); ++i)
        {
            const auto& record = records[i];
            if (!matching(record).empty()) continue;
            // This import fills gaps for ordinary stars. Ultracool and compact
            // objects already have dedicated source catalogs and calibrations.
            const std::string classification = record.at("class");
            if (classification != "LM" && classification != "LM?" && classification != "*") continue;
            constexpr double mas_to_radians = fiftyseventh / 3600000;
            const double source_parallax = record.at("parallax");
            if (!(source_parallax > 0)) continue;
            double parallax = source_parallax;
            const auto parallax_source = record.value("parallax_source", std::string());
            std::string parallax_donor;
            if (parallax_source.compare(0, 5, "FROM:") == 0)
            {
                const auto donor = names.find(stellar_alias_key(parallax_source.substr(5)));
                if (donor != names.end() && donor->second.size() == 1)
                {
                    const Star* candidate = *donor->second.begin();
                    const double measured = candidate->parallax / mas_to_radians;
                    // An inherited parallax represents the donor's measurement.
                    // Keep the source value if the catalogs disagree beyond its uncertainty.
                    if (candidate->distance_known && measured > 0
                        && fabs(measured - source_parallax) <= record.value("parallax_error", 0.0))
                    {
                        parallax = measured;
                        parallax_donor = candidate->name;
                    }
                }
            }
            const std::string identity = record.at("id");
            auto star = std::make_unique<Star>();
            snprintf(star->name, sizeof(star->name), "%s", identity.c_str());
            snprintf(star->Gliese, sizeof(star->Gliese), "%s", identity.c_str());
            star->namelen = strlen(star->name);
            for (const auto& alias : record.at("aliases"))
            {
                const auto name = alias.get<std::string>();
                if (alias_frequency.at(stellar_alias_key(name)) == 1) star->add_catalog_alias(name);
            }
            const std::string spectrum = record.at("spectrum");
            if (!spectrum.empty())
            {
                snprintf(star->spectral_type, sizeof(star->spectral_type), "%s", spectrum.c_str());
                const double sequence = Star::get_mseqidx_from_sptyp(star->spectral_type);
                star->temperature = Star::interpolate_mseq_temp(sequence);
                star->BV_color = Star::interpolate_mseq_BV(sequence);
                star->estimate_mass();
                star->estimate_radius();
            }
            star->parallax = parallax * mas_to_radians;
            star->distance = 1000 * parsec / parallax;
            star->distance_known = true;
            set_icrs_astrometry(*star, record.at("ra").get<double>() * fiftyseventh,
                record.at("dec").get<double>() * fiftyseventh, record.at("year"),
                record.value("pmra", 0.0) * mas_to_radians, record.value("pmdec", 0.0) * mas_to_radians);
            star->radial_velocity = record.value("rv", 0.0) * 1000;
            star->apparent_magnitude = record.value("visual", 1e29);
            star->absolute_magnitude = 1e29;
            if (record.contains("visual"))
                star->absolute_magnitude = star->apparent_magnitude - 5 * log10(star->distance / (10 * parsec));
            star->stellar_parameters = {{"component_source", data.at("source")},
                {"parallax_source", parallax_source}, {"source_parallax_mas", source_parallax},
                {"system_source", record.value("system_source", "")}, {"source_class", classification}};
            if (!parallax_donor.empty()) star->stellar_parameters["parallax_donor"] = parallax_donor;
            star->update_location(simnow);
            if (!append_cel(star.get())) return added;
            names[stellar_alias_key(identity)].insert(star.release());
            ++added;
        }
    }
    return added;
}

int alienorum::CatalogReader::read_condensed_star_cat()
{
    condensed_star_orbits_loaded = false;
    condensed_brown_dwarfs_loaded = false;
    std::map<Star*, json> orbit_states;
    std::unordered_map<std::string, Star*> saved_stars;
    std::unordered_map<std::string, Star*> id_to_star;
    std::vector<Star*> catalog_stars;
    int num_read = 0, i, j;
    char buffer[16384];
    char field[64];
    double f, deg, mnt, sec;

    if (!hdcache)
    {
        hdcache = new Star*[MAX_HD+1];
        memset(hdcache, 0, sizeof(Star*)*(MAX_HD+1));
    }
    if (!hipcache)
    {
        hipcache = new Star*[MAX_HIP+1];
        memset(hipcache, 0, sizeof(Star*)*(MAX_HIP+1));
    }

    std::string str, path = get_condensed_starcat_name();
    refresh_gzip_file(path.c_str());
    FILE *fp = fopen(path.c_str(), "r");

    if (!fp) return 0;

    while (fgets(buffer, sizeof(buffer), fp))
    {
        if (abort_load) { fclose(fp); return num_read; }
        if (buffer[0] == '#')
        {
            std::istringstream header(buffer);
            std::string comment, version, signature;
            header >> comment >> version >> signature;
            if (version == "BROWN20PC1")
            {
                const auto source_signature = brown_dwarf_catalog_signature();
                condensed_brown_dwarfs_loaded = source_signature.empty() || signature == source_signature;
            }
            if (version == "ORBITS1")
            {
                const std::string source_signature = star_orbits_signature();
                condensed_star_orbits_loaded = source_signature.empty() || signature == source_signature;
            }
            continue;
        }
        // All fixed fields share this record's bounds.
        const size_t record_length = strlen(buffer);
        const auto read_field_onebased = [record_length](const char* record, size_t first, int last, char* value)
        {
            if (!first || first > record_length || last < static_cast<int>(first))
            {
                value[0] = 0;
                return;
            }
            const size_t offset = first - 1;
            const size_t count = std::min(static_cast<size_t>(last) - offset, record_length - offset);
            memcpy(value, record + offset, count);
            value[count] = 0;
        };
        Star *s = new Star();
        s->epoch = catalog_j2000;
        read_field_onebased(buffer, 1, 14, field);
        const auto [extended_id, extended_parent] = extended_catalog_ids(std::string_view(buffer, record_length));
        const std::string record_id = extended_id.empty() ? trim(field) : std::string(extended_id);
        s->catalog_number = std::to_string(catalog_stars.size() + 1);

        read_field_onebased(buffer, 16, 54, field);

        str = trim(field);
        strcpy(s->name, str.c_str());
        s->namelen = strlen(s->name);
        s->origname = s->name;

        read_field_onebased(buffer, 56, 57, field);
        deg = atof(field) * 15;

        read_field_onebased(buffer, 59, 60, field);
        mnt = atof(field) * 15;

        read_field_onebased(buffer, 62, 65, field);
        sec = atof(field) * 15;

        s->right_ascension = (deg + mnt/60 + sec/3600) * fiftyseventh;

        read_field_onebased(buffer, 67, 67, field);
        int sgndecl = (field[0] == '-') ? -1 : 1;

        read_field_onebased(buffer, 68, 69, field);
        deg = atof(field);

        read_field_onebased(buffer, 71, 72, field);
        mnt = atof(field);

        read_field_onebased(buffer, 74, 75, field);
        sec = atof(field);

        s->declination = (deg + mnt/60 + sec/3600) * fiftyseventh * sgndecl;

        read_field_onebased(buffer, 77, 82, field);
        str = trim(field);
        double apparent = 0;
        // The writer represents an unknown magnitude with a sign and otherwise blank digits.
        // Keep Star's unknown-value default unless the field contains a complete finite number.
        if (parse_numeric_value(str, apparent) &&
            std::isfinite(apparent) && apparent >= -40 && apparent < 99)
        {
            s->apparent_magnitude = apparent;
        }

        read_field_onebased(buffer, 84, 98, field);
        str = trim(field);
        strcpy(s->spectral_type, str.c_str());

        read_field_onebased(buffer, 456, 467, field);
        s->WD = trim(field);
        if (record_length > 655)
        {
            std::string clean_record;
            const char* cursor = buffer + 655;
            if (!extended_id.empty() || !extended_parent.empty())
            {
                clean_record.assign(buffer, record_length);
                erase_extended_catalog_ids(clean_record);
                cursor = clean_record.c_str() + 655;
            }
            const auto token = [&cursor](std::string& value)
            {
                while (std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
                const char* first = cursor;
                while (*cursor && !std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
                value.assign(first, cursor);
                return cursor != first;
            };
            const auto quoted = [&cursor, &token](std::string& value)
            {
                while (std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
                if (*cursor != '"') return token(value);
                ++cursor;
                value.clear();
                while (*cursor && *cursor != '"')
                {
                    if (*cursor == '\\')
                    {
                        ++cursor;
                        if (!*cursor) return false;
                    }
                    value += *cursor++;
                }
                if (!*cursor) return false;
                ++cursor;
                return true;
            };
            std::string version, value;
            while (token(version))
            {
                if (version == "CHEM1" && quoted(value))
                {
                    json chemistry = json::parse(value, nullptr, false);
                    normalize_uncertain_numbers(chemistry);
                    if (chemistry.is_object()) s->stellar_abundances = std::move(chemistry);
                }
                else if (version == "SYS1" && quoted(value))
                {
                    json system = json::parse(value, nullptr, false);
                    normalize_uncertain_numbers(system);
                    if (system.is_object()) s->stellar_system = std::move(system);
                }
                else if (version == "ROT1" && quoted(value))
                {
                    json rotation = json::parse(value, nullptr, false);
                    normalize_uncertain_numbers(rotation);
                    if (rotation.is_object()) s->stellar_rotation = std::move(rotation);
                }
                else if (version == "AGE1" && quoted(value))
                {
                    json age = json::parse(value, nullptr, false);
                    normalize_uncertain_numbers(age);
                    if (age.is_object()) s->stellar_age = std::move(age);
                }
                else if (version == "PAR1" && quoted(value))
                {
                    json parameters = json::parse(value, nullptr, false);
                    normalize_uncertain_numbers(parameters);
                    if (parameters.is_object()) s->stellar_parameters = std::move(parameters);
                }
                else if (version == "MET1" && quoted(value))
                {
                    json measurement = json::parse(value, nullptr, false);
                    normalize_uncertain_numbers(measurement);
                    if (measurement.is_array() && measurement.size() == 5 && measurement[0].is_number() &&
                        measurement[1].is_string() && measurement[4].is_string())
                    {
                        const double metallicity = measurement[0].get<double>();
                        if (std::isfinite(metallicity))
                        {
                            s->metallicity = metallicity;
                            s->set_metallicity_ratio(measurement[1].get<std::string>());
                            s->metallicity_source = measurement[4].get<std::string>();
                            if (measurement[2].is_number()) s->metallicity_error_upper = measurement[2].get<double>();
                            if (measurement[3].is_number()) s->metallicity_error_lower = measurement[3].get<double>();
                        }
                    }
                }
                else if (version == "ORB1" && quoted(value))
                {
                    json state = json::parse(value);
                    normalize_uncertain_numbers(state);
                    if (state.is_object())
                    {
                        const auto rotation = [](const json& value)
                        {
                            Rotation plane;
                            plane.from_json(value);
                            return json::array({plane.v.x, plane.v.y, plane.v.z, plane.a});
                        };
                        const int flags = (state.at("known_poles").get<bool>() ? 1 : 0) |
                            (state.at("lock_system").get<bool>() ? 2 : 0) |
                            (state.at("lock_equator").get<bool>() ? 4 : 0) |
                            (state.at("has_disk").get<bool>() ? 8 : 0) |
                            (state.at("rot_axis_known").get<bool>() ? 16 : 0) |
                            (state.at("distance_known").get<bool>() ? 32 : 0);
                        json elements = state.value("elements", json());
                        if (elements.is_array() && elements.size() == 8)
                        {
                            elements.push_back(0);
                            elements.push_back(0);
                        }
                        state = json::array({state.at("id"), state.value("center", -1), state.at("component"),
                            flags, rotation(state.at("system_plane")), rotation(state.at("orbital_plane")),
                            rotation(state.at("equatorial_plane")), state.at("obliquity"), state.at("equinox"),
                            state.at("disk_inclination"), state.at("disk_node"), state.at("disk_inner_edge"),
                            state.at("rot_inclination"), state.at("rot_node"), state.at("rotation_period"), elements});
                    }
                    saved_stars.emplace(baked_star_link_key(state.at(0)), s);
                    orbit_states.emplace(s, std::move(state));
                }
                else if (version == "CON1" && quoted(value) && value.size() == 3)
                {
                    strcpy(s->constellation, value.c_str());
                }
                else if (version == "SID1" && quoted(value))
                {
                    saved_stars.emplace(value, s);
                }
                else if (version == "AST1" && quoted(value))
                {
                    const auto position = json::parse(value, nullptr, false);
                    if (position.is_array() && position.size() == 4)
                    {
                        s->right_ascension = position[0];
                        s->declination = position[1];
                        s->epoch = position[2];
                        s->distance_known = position[3];
                    }
                }
                else if (version == "ALS1")
                {
                    while (quoted(value)) s->add_catalog_alias(value);
                }
            }
        }
        read_field_onebased(buffer, 469, 471, field);
        if (!strcmp(field, "SC2"))
        {
            read_field_onebased(buffer, 473, 512, field);
            s->gaia_wd_name = trim(field);
            read_field_onebased(buffer, 514, 533, field);
            s->gaia_source_id = strtoull(field, nullptr, 10);
            read_field_onebased(buffer, 535, 552, field);
            s->gaia_g_magnitude = atof(field);
            read_field_onebased(buffer, 554, 554, field);
            s->apparent_magnitude_estimated = field[0] == '1';
            read_field_onebased(buffer, 556, 556, field);
            s->wd_color_valid = field[0] == '1';
            read_field_onebased(buffer, 558, 560, field);
            s->wd_color_red = std::clamp(atoi(field), 0, 255);
            read_field_onebased(buffer, 562, 564, field);
            s->wd_color_green = std::clamp(atoi(field), 0, 255);
            read_field_onebased(buffer, 566, 568, field);
            s->wd_color_blue = std::clamp(atoi(field), 0, 255);
            read_field_onebased(buffer, 570, 601, field);
            s->wd_color_source = trim(field);
            read_field_onebased(buffer, 603, 634, field);
            s->wd_temperature_source = trim(field);
            read_field_onebased(buffer, 636, 655, field);
            s->wd_color_revision = strtoull(field, nullptr, 10);
        }
        else if (strlen(buffer) > 468)
        {
            std::istringstream metadata(buffer + 468);
            metadata >> std::quoted(s->gaia_wd_name) >> s->gaia_source_id
                     >> s->gaia_g_magnitude >> s->apparent_magnitude_estimated;
            metadata >> s->wd_color_valid;
            unsigned int red, green, blue;
            if (metadata >> red >> green >> blue >> std::quoted(s->wd_color_source))
            {
                s->wd_color_red = std::min(255u, red);
                s->wd_color_green = std::min(255u, green);
                s->wd_color_blue = std::min(255u, blue);
                std::string version;
                if (metadata >> version && version == "WDC1")
                {
                    metadata >> std::quoted(s->wd_temperature_source) >> s->wd_color_revision;
                }
            }
            else
            {
                s->wd_color_valid = false;
            }
        }

        read_field_onebased(buffer, 100, 105, field);
        if (parse_numeric_value(field, s->BV_color)) s->is_bv_observed = true;

        read_field_onebased(buffer, 107, 112, field);
        s->UB_color = atof(field);

        read_field_onebased(buffer, 114, 119, field);
        s->HD = atoi(field);
        hdcache[s->HD] = s;

        read_field_onebased(buffer, 121, 126, field);
        s->HIP = atoi(field);
        hipcache[s->HIP] = s;

        read_field_onebased(buffer, 128, 133, field);
        s->HR = atoi(field);

        read_field_onebased(buffer, 135, 140, field);
        s->SB9 = atoi(field);

        read_field_onebased(buffer, 142, 144, field);
        s->FlamsteedNo = atoi(field);

        read_field_onebased(buffer, 146, 152, field);
        str = trim(field);
        if (str.size())
        {
            strcpy(s->Bayer, str.c_str());
            s->BayerGrkno = grkno_from_abbrev(s->Bayer);
        }

        read_field_onebased(buffer, 154, 168, field);
        str = trim(field);
        strcpy(s->Gliese, str.c_str());

        read_field_onebased(buffer, 170, 172, field);
        s->GouldNo = atoi(field);

        read_field_onebased(buffer, 174, 176, field);
        strcpy(s->Gouldcons, field);

        Constellation *mycons = nullptr;
        if (strlen(s->Bayer) || (s->FlamsteedNo > 0) || (s->GouldNo > 0))
        {
            if (!*s->constellation)
            {
                // Older catalogs stored the constellation in the second field of the designation.
                std::istringstream legacy(record_id);
                std::string first, abbreviation;
                if (legacy >> first >> abbreviation && abbreviation.size() == 3)
                    strcpy(s->constellation, abbreviation.c_str());
            }
            if (!*s->constellation && *s->Bayer)
            {
                const std::string designation = s->Bayer;
                const auto space = designation.rfind(' ');
                if (space != std::string::npos && designation.size() == space + 4)
                    strcpy(s->constellation, designation.c_str() + space + 1);
            }
            j = constellations.size();
            for (i = 0; i < j && !mycons; i++)
            {
                if (constellations[i].abbrev == s->constellation)
                {
                    mycons = &constellations[i];
                }
            }
        }

        if (s->FlamsteedNo > 0)
        {
            str = std::to_string(s->FlamsteedNo) + std::string(" ");
            if (s->FlamsteedNo < 10) str += std::string(" ");
            str += std::string(s->constellation);
            strcpy(s->Flamsteed, str.c_str());

            if (mycons)
            {
                mycons->Flamsteed_stars.emplace(s->FlamsteedNo, s);
            }
        }

        if (mycons && s->BayerGrkno >= 0)
        {
            mycons->Bayer_stars.emplace(s->BayerGrkno, s);
        }
        if (mycons && s->GouldNo > 0)
        {
            mycons->Gould_stars.emplace(s->GouldNo, s);
        }

        read_field_onebased(buffer, 178, 188, field);
        s->proper_motion_RA = atof(field);

        read_field_onebased(buffer, 190, 200, field);
        s->proper_motion_decl = atof(field);

        read_field_onebased(buffer, 202, 212, field);
        s->radial_velocity = atof(field);

        read_field_onebased(buffer, 214, 224, field);
        s->parallax = atof(field);

        read_field_onebased(buffer, 226, 236, field);
        s->distance = atof(field) * light_year;
        s->update_location(simnow);
        if (s->parallax > 0) s->distance_known = true;

        read_field_onebased(buffer, 238, 243, field);
        double absolute = 0;
        s->absolute_magnitude = parse_numeric_value(field, absolute) && std::isfinite(absolute) && fabs(absolute) < 99
            ? absolute : 1e29;
        const double old_plx = s->parallax * 3600 * fiftyseven;
        const double corrected_plx = corrected_wd_parallax(s->WD, old_plx);
        const double corrected_visual = corrected_wd_visual_magnitude(s->WD, s->apparent_magnitude);
        if (corrected_plx > 0 && std::abs(corrected_plx - old_plx) > 1e-5)
        {
            s->distance = parsec / corrected_plx;
            s->parallax = corrected_plx * fiftyseventh / 3600;
            s->distance_known = true;
            s->absolute_magnitude = 1e29;
            s->update_location(simnow);
        }
        if (corrected_visual > s->apparent_magnitude)
        {
            if (!(corrected_plx > 0) && std::abs(s->absolute_magnitude) < 99)
            {
                s->distance = CelestialObject::distance_from_magnitudes(corrected_visual, s->absolute_magnitude);
                s->update_location(simnow);
            }
            s->apparent_magnitude = corrected_visual;
        }
        if (s->absolute_magnitude >= 99 && std::isfinite(s->apparent_magnitude)
            && s->apparent_magnitude >= -40 && s->apparent_magnitude < 99
            && std::isfinite(s->distance) && s->distance > 0)
        {
            s->absolute_magnitude = s->apparent_magnitude - 5 * log10(s->distance / (10 * parsec));
        }

        read_field_onebased(buffer, 245, 255, field);
        s->mass = atof(field) * solar_mass;
        const bool can_calibrate = s->spectral_type[0] || s->is_bv_observed || s->absolute_magnitude < 99;
        if (s->mass < jupiter_mass && can_calibrate && !(s->mass > 0 && s->stellar_parameters.contains("mass_method")))
            s->mass = s->estimate_mass();

        read_field_onebased(buffer, 257, 267, field);
        s->volumetric_mean_radius = atof(field) * solar_radius;
        if (!(s->volumetric_mean_radius > 0) || !std::isfinite(s->volumetric_mean_radius) ||
            (!s->is_white_dwarf() && s->volumetric_mean_radius < 0.5 * jupiter_radius))
        {
            if (can_calibrate) s->volumetric_mean_radius = s->estimate_radius();
        }

        read_field_onebased(buffer, 269, 274, field);
        s->temperature = atof(field);

        read_field_onebased(buffer, 276, 285, field);
        s->sidereal_rotational_period = atof(field) * oneday;
        if (!s->sidereal_rotational_period) estimate_brown_rotation(s);
        if (!s->sidereal_rotational_period) s->sidereal_rotational_period = oneday*25;

        read_field_onebased(buffer, 287, 300, field);
        str = extended_parent.empty() ? trim(field) : std::string(extended_parent);
        if (str.size())
        {
            s->orbit = new Orbit();
            s->orbit->center_name = str;
        }

        read_field_onebased(buffer, 302, 313, field);
        if (s->orbit) s->orbit->period = atof(field) * oneday;

        read_field_onebased(buffer, 315, 326, field);
        if (s->orbit) s->orbit->semimajor_axis = atof(field) * AU;

        read_field_onebased(buffer, 328, 339, field);
        if (s->orbit) s->orbit->eccentricity = atof(field);

        read_field_onebased(buffer, 341, 348, field);
        if (s->orbit) s->orbit->arg_periapsis = atof(field) * fiftyseventh;

        read_field_onebased(buffer, 350, 357, field);
        if (s->orbit) s->orbit->mean_anomaly = atof(field) * fiftyseventh;

        read_field_onebased(buffer, 359, 372, field);
        if (s->orbit) s->orbit->epoch = atof(field);

        read_field_onebased(buffer, 374, 381, field);
        f = atof(field) * fiftyseventh;
        if (s->orbit) s->orbit->heliocentric_inclination = f;

        read_field_onebased(buffer, 383, 390, field);
        f = atof(field) * fiftyseventh;
        if (s->orbit) s->orbit->heliocentric_node = f;

        read_field_onebased(buffer, 392, 403, field);
        s->variability_period = atof(field) * oneday;

        read_field_onebased(buffer, 405, 410, field);
        s->minmag = atof(field);

        read_field_onebased(buffer, 412, 417, field);
        s->maxmag = atof(field);

        read_field_onebased(buffer, 419, 435, field);
        s->epoch_max_brightness = atof(field);

        read_field_onebased(buffer, 437, 437, field);
        if (field[0] == 'E') s->is_eclipsing_binary = true;

        read_field_onebased(buffer, 439, 440, field);
        str = trim(field);
        if (str.size() >= 2)
        {
            s->Bonn_survey[0] = str[0];
            s->Bonn_survey[1] = str[1];

            read_field_onebased(buffer, 442, 445, field);
            const std::string zone = trim(field);
            s->Bonn_survey_sign = !zone.empty() && zone.front() == '-' ? '-' : '+';
            s->Bonn_survey_declination = atoi(field);

            read_field_onebased(buffer, 447, 452, field);
            s->Bonn_survey_sequential = atoi(field);

            std::string dmkey = bonn_survey_key(s->Bonn_survey, s->Bonn_survey_declination, s->Bonn_survey_sequential, s->Bonn_survey_sign);
            if (dmkey.size() && !dmcache.count(dmkey)) dmcache[dmkey] = s;
        }

        read_field_onebased(buffer, 454, 454, field);
        if (field[0] == 'Y') s->has_custom_name = true;

        if (s->stellar_system.is_object() && s->stellar_system.contains("astrometry"))
        {
            const auto& exact = s->stellar_system.at("astrometry");
            s->right_ascension = exact.at("ra_deg").get<double>() * fiftyseventh;
            s->declination = exact.at("dec_deg").get<double>() * fiftyseventh;
            s->distance = exact.at("distance_pc").get<double>() * parsec;
            s->epoch = exact.at("epoch_jd");
            s->update_location(simnow);
        }
        catalog_stars.push_back(s);
        append_cel(s);
        if (!record_id.empty()) id_to_star.emplace(record_id, s);
        num_read++;

        if (!(num_read & 0x1fff)) loading_msg = std::string("Loading star catalog (") + std::string(s->catalog_number) + std::string(")...");
    }

    fclose(fp);
    ((Star*)cels[0])->distance_known = true;
    for (Star* object : catalog_stars)
    {
        apply_stellar_abundances(object);
        object->repair_estimated_mass();
    }

    const auto find_saved_star = [&](const json& key) -> Star*
    {
        auto found = saved_stars.find(baked_star_link_key(key));
        if (found != saved_stars.end()) return found->second;
        // Early snapshots used row numbers without a separate identity record.
        if (key.is_number_integer())
        {
            const int index = key.get<int>();
            if (index >= 0 && static_cast<size_t>(index) < catalog_stars.size()) return catalog_stars[index];
        }
        return nullptr;
    };

    loading_msg = std::string("Verifying star orbits...");

    std::vector<Star*> orbiting_stars;
    orbiting_stars.reserve(16384);

    for (i = 0; cels[i]; i++)
    {
        if (cels[i]->type == star)
        {
            Star *s = (Star*)cels[i];
            if (s->orbit && !s->orbit->center_name.empty())
            {
                orbiting_stars.push_back(s);
            }
        }
    }

    for (size_t k = 0; k < orbiting_stars.size(); k++)
    {
        Star *s = orbiting_stars[k];
        auto saved = orbit_states.find(s);
        if (saved != orbit_states.end() && find_saved_star(saved->second.at(1))) continue;
        auto it = id_to_star.find(s->orbit->center_name);
        if (it != id_to_star.end() && it->second != s)
        {
            Star *A = it->second;
            s->orbit->center = A;
            s->origcenname = A->name;
            if (!s->multisys || s->multisys != A->multisys)
            {
                if (!A->multisys)
                {
                    A->multisys = new StarMulti();
                    A->multisys->add_member(A, 'A');
                }
                char component = 0;
                const std::string identity = s->name;
                if (identity.size() >= 2 && identity[identity.size() - 2] == ' ' &&
                    identity.back() >= 'B' && identity.back() <= 'Z') component = identity.back();
                if (!component || (A->multisys->get_member(component) && A->multisys->get_member(component) != s))
                    component = A->multisys->next_available();
                if (component >= 'B' && component <= 'Z') s->set_component(component, A);
            }

            if (s->orbit->heliocentric_inclination || s->orbit->heliocentric_node)
            {
                A->known_poles = true;
                A->obliquity = 0;
                A->equinox = 0;
                if (!A->location.system_center.magnitude())
                {
                    A->location.system_center = Point::from_ra_dec(A->right_ascension, A->declination, A->distance);
                }
                A->location.local_system_plane = system_plane_from_incl_and_node(
                    s->orbit->heliocentric_inclination,
                    s->orbit->heliocentric_node,
                    A->location.system_center);
                A->location.orbital_plane = A->location.local_system_plane;
                A->location.equatorial_plane = A->location.local_system_plane;
                A->lock_system_plane = true;
                A->lock_equatorial_plane = true;

                s->location = A->location;
                s->location.local_system_plane = A->location.local_system_plane;
                s->location.orbital_plane = A->location.local_system_plane;
                s->location.equatorial_plane = A->location.equatorial_plane;
                s->lock_system_plane = true;
                s->lock_equatorial_plane = true;
                s->known_poles = true;
                s->obliquity = 0;
                s->equinox = 0;
            }
            else
            {
                s->location = A->location;
            }
        }

        if (!(k & 0xff))
        {
            loading_msg = std::string("Verifying ") + s->catalog_number + std::string("...");
        }
    }

    // Establish explicit physical groups before restoring nested orbit centers.
    std::map<std::string, StarMulti*> physical_groups;
    for (const auto& [object, state] : orbit_states)
    {
        if (!object->stellar_system.is_object()) continue;
        const std::string identity = object->stellar_system.at("system");
        StarMulti*& group = physical_groups[identity];
        if (!group) group = new StarMulti();
        const char component = state.at(2).get<int>();
        if (component >= 'A' && component <= 'Z') group->add_member(object, component);
    }

    // Restore baked states last: the legacy reconstruction above infers planes and
    // would otherwise overwrite measured rotation axes and disk orientations.
    std::vector<std::pair<int, Star*>> restoration_order;
    restoration_order.reserve(orbit_states.size());
    for (const auto& [star, state] : orbit_states)
    {
        int depth = 0;
        auto current = orbit_states.find(star);
        while (current != orbit_states.end() && depth < 26)
        {
            Star* parent = find_saved_star(current->second.at(1));
            if (!parent || parent == star || parent == current->first) break;
            ++depth;
            current = orbit_states.find(parent);
        }
        restoration_order.emplace_back(depth, star);
    }
    std::sort(restoration_order.begin(), restoration_order.end(), [](const auto& a, const auto& b)
    {
        return std::tie(a.first, a.second->seqno) < std::tie(b.first, b.second->seqno);
    });
    // Attach parents first so a nested companion retains its saved slot.
    for (const auto& entry : restoration_order)
    {
        Star* s = entry.second;
        const auto& state = orbit_states.at(s);
        if (!baked_star_link_key(state.at(1)).empty())
        {
            Star* saved_center = find_saved_star(state.at(1));
            if (saved_center && saved_center != s)
            {
                if (!s->orbit) s->orbit = new Orbit();
                s->orbit->center = saved_center;
                s->orbit->center_name = saved_center->catalog_number;
                s->origcenname = saved_center->name;
                char component = state.at(2).get<int>();
                if (!component)
                {
                    const std::string identity = s->name;
                    if (identity.size() >= 2 && identity[identity.size() - 2] == ' ' &&
                        identity.back() >= 'B' && identity.back() <= 'Z') component = identity.back();
                    else component = saved_center->multisys ? saved_center->multisys->next_available() : 'B';
                }
                if (component >= 'B' && component <= 'Z')
                {
                    if (!saved_center->multisys)
                    {
                        saved_center->multisys = new StarMulti();
                        saved_center->multisys->add_member(saved_center, 'A');
                    }
                    s->set_component(component, saved_center);
                }
            }
        }
        const int flags = state.at(3);
        if (!state.at(15).is_null())
        {
            if (!s->orbit) s->orbit = new Orbit();
            if (!s->orbit->center && state.size() > 16) state.at(16).get_to(s->orbit->center_name);
            const auto& elements = state.at(15);
            s->orbit->period = elements.at(0);
            s->orbit->semimajor_axis = elements.at(1);
            s->orbit->eccentricity = elements.at(2);
            s->orbit->arg_periapsis = elements.at(3);
            s->orbit->mean_anomaly = elements.at(4);
            s->orbit->epoch = elements.at(5);
            s->orbit->heliocentric_inclination = elements.at(6);
            s->orbit->heliocentric_node = elements.at(7);
            s->orbit->heliocentric_inclination_assumed = flags & 64;
            s->orbit->heliocentric_node_assumed = flags & 128;
            s->orbit->inclination = elements.at(8);
            s->orbit->ascending_node = elements.at(9);
            if (elements.size() > 10) s->orbit->photocentric_semimajor_axis = elements.at(10);
        }
        s->known_poles = flags & 1;
        s->lock_system_plane = flags & 2;
        s->lock_equatorial_plane = flags & 4;
        s->has_disk = flags & 8;
        s->rot_axis_known = flags & 16;
        s->distance_known = flags & 32;
        const auto restore_rotation = [](Rotation& plane, const json& values)
        {
            plane.v = Point(values.at(0), values.at(1), values.at(2));
            plane.a = values.at(3);
        };
        restore_rotation(s->location.local_system_plane, state.at(4));
        restore_rotation(s->location.orbital_plane, state.at(5));
        restore_rotation(s->location.equatorial_plane, state.at(6));
        state.at(7).get_to(s->obliquity);
        state.at(8).get_to(s->equinox);
        state.at(9).get_to(s->disk_heliocen_inclination);
        state.at(10).get_to(s->disk_heliocen_node);
        state.at(11).get_to(s->disk_inner_edge_sma);
        state.at(12).get_to(s->rot_heliocen_incl);
        state.at(13).get_to(s->rot_heliocen_node);
        state.at(14).get_to(s->sidereal_rotational_period);
    }

    // A known component can share a primary without a published orbit.
    for (const auto& [star, state] : orbit_states)
    {
        if (star->orbit || catalog_id_primary(*star) != star) continue;
        Star* primary = nullptr;
        char slot = state.at(2).get<int>();
        if (state.size() > 17) primary = find_saved_star(state.at(17));
        if (!primary || primary == star || primary->deleted || slot < 'B' || slot > 'Z' ||
            catalog_id_primary(*primary) != primary) continue;
        if (!primary->multisys) (new StarMulti())->add_member(primary, 'A');
        if (!primary->multisys->get_member(slot)) primary->multisys->add_member(star, slot);
    }

    const auto astrometry_overrides = read_stellar_astrometry_overrides();
    for (auto* star : catalog_stars) apply_stellar_astrometry_override(*star, astrometry_overrides);
    reconcile_catalog_star_copies();
    std::unordered_set<std::string> unauthored_orbit_magnitudes;
    std::ifstream orbit_source("catalogs/star_orbits.dat");
    for (std::string row; std::getline(orbit_source, row);)
    {
        if (row.size() < 47 || row.front() == '#') continue;
        const std::string name = trim(row.substr(24, 23));
        double magnitude = 0;
        if (row.size() <= 176 || !parse_numeric_value(row.substr(176, 15), magnitude))
            unauthored_orbit_magnitudes.insert(name);
        else
            unauthored_orbit_magnitudes.erase(name);
    }
    for (auto* star : catalog_stars)
    {
        const bool orbit_source_without_magnitude = unauthored_orbit_magnitudes.count(star->name);
        if (star->absolute_magnitude == 0 && star->apparent_magnitude >= 99 && orbit_source_without_magnitude)
            star->absolute_magnitude = 1e29;
        repair_brown_catalog_star(*star);
        estimate_catalog_absolute_magnitude(*star, true, orbit_source_without_magnitude);
        reconcile_catalog_companion_photometry(*star);
    }
    const int nearby_components = load_nearby_catalog_components(catalog_stars);
    read_stellar_exonames();
    return num_read + nearby_components;
}

void CatalogReader::read_field_onebased(const char *buffer, size_t start, int end, char *out)
{
    if (start > strlen(buffer))
    {
        out[0] = 0;
        return;
    }
    start--;
    int len = end - start;
    int i;
    for (i=0; i<len; i++) if (!(out[i] = buffer[i+start])) break;
    out[i] = 0;
}

// Minimal pipe-delimited record I/O for the exoplanet derived caches. NAN/empty
// fields are written as nothing between pipes and read back the same way.
static void write_exo_double(FILE* fp, double v)
{
    if (isnan(v)) fputc('|', fp);
    else fprintf(fp, "%.10g|", v);
}

static void write_exo_string(FILE* fp, const std::string& s)
{
    for (char c : s) fputc((c == '|' || c == '\n' || c == '\r') ? ' ' : c, fp);
    fputc('|', fp);
}

static double read_exo_double(char*& cursor)
{
    char* pipe = strchr(cursor, '|');
    if (!pipe) return NAN;
    *pipe = 0;
    double v = cursor[0] ? atof(cursor) : NAN;
    cursor = pipe + 1;
    return v;
}

static std::string read_exo_string(char*& cursor)
{
    char* pipe = strchr(cursor, '|');
    if (!pipe) return "";
    *pipe = 0;
    std::string v = cursor;
    cursor = pipe + 1;
    return v;
}

namespace
{
    // Catalog units are nominal equatorial radii, not our Solar System mean radii.
    // IAU 2015 B3, https://arxiv.org/abs/1510.07674; archive conversion conventions:
    // https://dace.unige.ch/pythonAPI/tutorials/exoplanet/EXOPLANET-OtegiTable.html
    constexpr double exo_jupiter_to_earth_mass = 317.8284065946748;
    constexpr double exo_jupiter_to_earth_radius = 71492000.0 / 6378100;
    constexpr double exo_earth_radius_m = 6378100;

    void reconcile_exoplanet_physical_values(json& row)
    {
        if (!row.is_object()) return;
        if (!row.contains("source_measurements"))
        {
            json original = row;
            original.erase("physical_parameter_consensus");
            row["source_measurements"] = json::array({std::move(original)});
        }
        std::map<std::string, json> providers;
        const auto numeric = [](const json& item, const std::string& field)
        {
            const auto found = item.find(field);
            return found != item.end() && found->is_number() ? found->get<double>() : NAN;
        };
        for (const auto& original : row["source_measurements"])
        {
            if (!original.is_object()) continue;
            const double period = numeric(row, "pl_orbper"), other = numeric(original, "pl_orbper");
            if (period > 0 && other > 0 && fabs(period - other) > .05 * std::min(period, other)) continue;
            const std::string provider = original.value("source_catalog", "adopted");
            // Keep the latest retained solution from each provider; aliases are not extra votes.
            providers[provider] = original;
        }
        if (providers.size() > 1) providers.erase("adopted");
        for (const std::string family : {"pl_bmass", "pl_msini", "pl_rad"})
        {
            const bool radius = family == "pl_rad";
            const double conversion = radius ? exo_jupiter_to_earth_radius : exo_jupiter_to_earth_mass;
            json candidates = json::array();
            for (const auto& [provider, original] : providers)
            {
                for (const std::string unit : {"e", "j"})
                {
                    const std::string field = family + unit;
                    const double value = numeric(original, field);
                    if (!std::isfinite(value) || value <= 0) continue;
                    const double scale = unit == "j" ? conversion : 1;
                    // Fallback order: NASA Earth, NASA Jupiter, EU Jupiter, EU Earth.
                    // Earth fields retain precision for small NASA planets; EU's native unit is Jupiter.
                    const int priority = provider == "NASA" ? (unit == "e" ? 0 : 1)
                        : provider == "EU" ? (unit == "j" ? 2 : 3) : (unit == "e" ? 4 : 5);
                    json candidate = {{"provider", provider}, {"field", field}, {"value_earth_units", value * scale},
                        {"priority", priority}};
                    for (const std::string suffix : {"err1", "err2"})
                    {
                        const double error = numeric(original, field + suffix);
                        if (std::isfinite(error)) candidate[suffix] = fabs(error) * scale;
                    }
                    const double limit = family == "pl_msini" ? NAN
                        : numeric(original, radius ? "pl_radelim" : "pl_bmasselim");
                    if (std::isfinite(limit)) candidate["limit"] = limit;
                    if (family == "pl_bmass") candidate["provenance"] = original.value("pl_bmassprov", "");
                    candidates.push_back(std::move(candidate));
                }
            }
            if (candidates.empty()) continue;
            std::sort(candidates.begin(), candidates.end(), [](const json& a, const json& b)
            {
                return a["priority"].get<int>() < b["priority"].get<int>();
            });
            const size_t count = candidates.size();
            if (count > 4) continue; // Only the two identified providers can form a four-way vote.
            unsigned selected = 1, largest = 0;
            bool tied = false;
            for (unsigned subset = 1; subset < (1u << count); ++subset)
            {
                double low = INFINITY, high = 0;
                unsigned size = 0;
                bool compatible = true;
                std::string provenance;
                double limit = NAN;
                for (size_t i = 0; i < count; ++i)
                    if (subset & (1u << i))
                    {
                        const auto& candidate = candidates[i];
                        const double other_limit = candidate.value("limit", 0.0);
                        if (std::isfinite(limit) && other_limit != limit) compatible = false;
                        limit = other_limit;
                        const std::string other_provenance = candidate.value("provenance", "");
                        if (!provenance.empty() && !other_provenance.empty() && provenance != other_provenance) compatible = false;
                        if (!other_provenance.empty()) provenance = other_provenance;
                        const double value = candidates[i]["value_earth_units"];
                        low = std::min(low, value);
                        high = std::max(high, value);
                        ++size;
                    }
                // Three percent accommodates rounded unit conversions, not independent error bars.
                if (!compatible || high > low * 1.03) continue;
                if (size > largest)
                {
                    selected = subset;
                    largest = size;
                    tied = false;
                }
                else if (size == largest) tied = true;
            }
            const bool majority = !tied && largest > count / 2;
            if (!majority) selected = 1;
            double sum = 0, low = INFINITY, high = 0, upper = NAN, lower = NAN;
            unsigned accepted = 0;
            for (size_t i = 0; i < count; ++i)
            {
                candidates[i]["accepted"] = (selected & (1u << i)) != 0;
                if (!(selected & (1u << i))) continue;
                const auto& candidate = candidates[i];
                if (!accepted)
                {
                    if (family != "pl_msini")
                    {
                        const std::string limit_field = radius ? "pl_radelim" : "pl_bmasselim";
                        if (candidate.contains("limit")) row[limit_field] = candidate["limit"];
                        else row.erase(limit_field);
                    }
                    if (family == "pl_bmass" && !candidate.value("provenance", "").empty()) row["pl_bmassprov"] = candidate["provenance"];
                }
                const double value = candidate["value_earth_units"];
                sum += value;
                low = std::min(low, value);
                high = std::max(high, value);
                ++accepted;
                if (candidate.contains("err1")) upper = std::isfinite(upper)
                    ? std::max(upper, candidate["err1"].get<double>()) : candidate["err1"].get<double>();
                if (candidate.contains("err2")) lower = std::isfinite(lower)
                    ? std::max(lower, candidate["err2"].get<double>()) : candidate["err2"].get<double>();
            }
            const double mean = sum / accepted;
            for (const std::string unit : {"e", "j"})
            {
                const double scale = unit == "j" ? conversion : 1;
                row[family + unit] = mean / scale;
                // Duplicate conversions do not supply independent precision: no sqrt(N) reduction.
                row[family + unit + "err1"] = std::isfinite(upper) ? json(std::max(upper, high - mean) / scale) : json(nullptr);
                row[family + unit + "err2"] = std::isfinite(lower) ? json(-std::max(lower, mean - low) / scale) : json(nullptr);
            }
            row["physical_parameter_consensus"][family] = {{"candidates", std::move(candidates)},
                {"value_earth_units", mean}, {"selection", majority && accepted > 1 ? "majority_mean" : "source_precedence"},
                {"fractional_agreement", .03}, {"correlated_unit_conversions", true},
                {"fallback_order", "NASA_Earth,NASA_Jupiter,EU_Jupiter,EU_Earth"}};
        }
    }
}

static std::string normalized_exoplanet_designation(std::string value)
{
    std::replace(value.begin(), value.end(), '\t', ' ');
    return value;
}

ExoRow CatalogReader::exorow_from_json(const json& source, bool* ok)
{
    json row = source;
    normalize_uncertain_numbers(row);
    reconcile_exoplanet_physical_values(row);
    ExoRow r;
    *ok = false;
    if (rejected_exoplanet_status(row)) return r;

    // Ensure baseline primary keys exist
    auto it_pl = row.find("pl_name");
    auto it_host = row.find("hostname");
    auto it_smax = row.find("pl_orbsmax");
    auto it_per = row.find("pl_orbper");

    bool has_smax = (it_smax != row.end() && !it_smax->is_null() && it_smax->is_number());
    bool has_per = (it_per != row.end() && !it_per->is_null() && it_per->is_number());

    if (it_pl == row.end() || it_pl->is_null() || !it_pl->is_string() || it_pl->get<std::string>().empty()
            || it_host == row.end() || it_host->is_null() || !it_host->is_string() || it_host->get<std::string>().empty()
            || (!has_smax && !has_per)
       )
    {
        return r;
    }

    r.pl_name = normalized_exoplanet_designation(it_pl->get<std::string>());
    r.hostname = normalized_exoplanet_designation(it_host->get<std::string>());

    auto gets = [&row](const char* key) -> std::string
    {
        auto it = row.find(key);
        return (it != row.end() && !it->is_null() && it->is_string()) ? it->get<std::string>() : "";
    };

    r.companion_aliases = gets("alt_target_name");
    r.catalog_candidate = tentative_exoplanet_status(row);
    r.hd_name  = gets("hd_name");
    r.hip_name = gets("hip_name");

    auto getd = [&row](const char* key) -> double
    {
        auto it = row.find(key);
        return (it != row.end() && !it->is_null() && it->is_number()) ? it->get<double>() : NAN;
    };

    r.sy_dist = getd("sy_dist");
    r.ra = getd("ra");
    r.dec = getd("dec");
    r.st_lum = getd("st_lum");
    r.sy_vmag = getd("sy_vmag");
    r.st_teff = getd("st_teff");
    r.st_mass = getd("st_mass");
    r.st_rad = getd("st_rad");
    r.st_rotp = getd("st_rotp");
    r.st_age = getd("st_age");
    r.st_ageerr1 = getd("st_ageerr1");
    r.st_ageerr2 = getd("st_ageerr2");
    r.st_agelim = getd("st_agelim");
    r.pl_bmassprov = gets("pl_bmassprov");
    r.pl_bmasselim = getd("pl_bmasselim");
    r.pl_radelim = getd("pl_radelim");
    r.pl_bmasseerr1 = getd("pl_bmasseerr1");
    r.pl_bmasseerr2 = getd("pl_bmasseerr2");
    r.pl_bmassjerr1 = getd("pl_bmassjerr1");
    r.pl_bmassjerr2 = getd("pl_bmassjerr2");
    r.pl_radeerr1 = getd("pl_radeerr1");
    r.pl_radeerr2 = getd("pl_radeerr2");
    r.pl_radjerr1 = getd("pl_radjerr1");
    r.pl_radjerr2 = getd("pl_radjerr2");
    const double metallicity_limit = getd("st_metlim");
    if (!std::isfinite(metallicity_limit) || metallicity_limit == 0)
    {
        r.st_met = getd("st_met");
        r.st_meterr1 = getd("st_meterr1");
        r.st_meterr2 = getd("st_meterr2");
        r.st_metratio = gets("st_metratio");
        r.st_met_source = gets("st_met_source");
    }

    auto it_spec = row.find("st_spectype");
    if (it_spec != row.end() && !it_spec->is_null() && it_spec->is_string())
    {
        r.st_spectype = it_spec->get<std::string>();
        size_t pos = r.st_spectype.find("&plusmn;");
        if (pos != std::string::npos)
        {
            r.st_spectype.replace(pos, 8, "\xf1");
        }
    }

    const double transit_flag = getd("tran_flag");
    std::string method = gets("discoverymethod");
    if (method.empty()) method = gets("detection_type");
    std::transform(method.begin(), method.end(), method.begin(), [](unsigned char c) { return std::tolower(c); });
    bool transit_method = false;
    std::istringstream methods(method);
    std::string token;
    while (std::getline(methods, token, ','))
    {
        token = trim(token);
        transit_method = transit_method || token == "transit" || token == "primary transit";
    }
    r.transiting = std::isfinite(transit_flag) ? transit_flag == 1 : transit_method;
    if (row.contains("tran_flag") && row.at("tran_flag").is_boolean()) r.transiting = row.at("tran_flag").get<bool>();
    const std::string radius_provenance = gets("pl_radprov");
    r.radius_observed = r.transiting || radius_provenance == "Measured" || radius_provenance == "Observed";
    if (row.contains("radius_observed") && row["radius_observed"].is_boolean())
        r.radius_observed = row["radius_observed"].get<bool>();
    r.pl_orbincl = getd("pl_orbincl");
    r.pl_orbinclerr1 = getd("pl_orbinclerr1");
    r.pl_orbinclerr2 = getd("pl_orbinclerr2");
    r.pl_msinij = getd("pl_msinij");
    r.pl_msinie = getd("pl_msinie");
    r.pl_bmassj = getd("pl_bmassj");
    r.pl_bmasse = getd("pl_bmasse");
    r.pl_radj = getd("pl_radj");
    r.pl_rade = getd("pl_rade");
    r.pl_trueobliq = getd("pl_trueobliq");
    r.pl_orbtper = getd("pl_orbtper");
    r.pl_orblper = getd("pl_orblper");
    r.pl_tranmid = getd("pl_tranmid");
    r.pl_orbper = getd("pl_orbper");
    r.pl_orbsmax = getd("pl_orbsmax");
    r.pl_orbeccen = getd("pl_orbeccen");

    if (isnan(r.pl_orbper) && !isnan(r.pl_orbsmax) && !isnan(r.st_mass) && r.st_mass > 0)
    {
        r.pl_orbper = 365.25 * sqrt(r.pl_orbsmax * r.pl_orbsmax * r.pl_orbsmax / r.st_mass);
    }
    else if (isnan(r.pl_orbsmax) && !isnan(r.pl_orbper) && !isnan(r.st_mass) && r.st_mass > 0)
    {
        double per_yr = r.pl_orbper / 365.25;
        r.pl_orbsmax = cbrt(r.st_mass * per_yr * per_yr);
    }

    *ok = true;
    return r;
}

void CatalogReader::exorow_write_line(FILE* fp, const ExoRow& row)
{
    write_exo_string(fp, row.pl_name);
    write_exo_string(fp, row.hostname);
    write_exo_string(fp, row.hd_name);
    write_exo_string(fp, row.hip_name);
    write_exo_string(fp, row.st_spectype);

    write_exo_double(fp, row.sy_dist);
    write_exo_double(fp, row.ra);
    write_exo_double(fp, row.dec);
    write_exo_double(fp, row.st_lum);
    write_exo_double(fp, row.sy_vmag);
    write_exo_double(fp, row.st_teff);
    write_exo_double(fp, row.st_mass);
    write_exo_double(fp, row.st_rad);
    write_exo_double(fp, row.st_rotp);
    write_exo_double(fp, row.pl_orbincl);
    write_exo_double(fp, row.pl_msinij);
    write_exo_double(fp, row.pl_msinie);
    write_exo_double(fp, row.pl_bmassj);
    write_exo_double(fp, row.pl_bmasse);
    write_exo_double(fp, row.pl_radj);
    write_exo_double(fp, row.pl_rade);
    write_exo_double(fp, row.pl_trueobliq);
    write_exo_double(fp, row.pl_orbtper);
    write_exo_double(fp, row.pl_orblper);
    write_exo_double(fp, row.pl_tranmid);
    write_exo_double(fp, row.pl_orbper);
    write_exo_double(fp, row.pl_orbsmax);
    write_exo_double(fp, row.pl_orbeccen);
    write_exo_double(fp, row.pl_orbinclerr1);
    write_exo_double(fp, row.pl_orbinclerr2);
    write_exo_double(fp, row.st_met);
    write_exo_double(fp, row.st_meterr1);
    write_exo_double(fp, row.st_meterr2);
    write_exo_string(fp, row.st_metratio);
    write_exo_string(fp, row.st_met_source);
    write_exo_string(fp, row.pl_bmassprov);
    const double errors[] =
    {
        row.pl_bmasseerr1, row.pl_bmasseerr2, row.pl_bmassjerr1, row.pl_bmassjerr2,
        row.pl_radeerr1, row.pl_radeerr2, row.pl_radjerr1, row.pl_radjerr2, row.pl_bmasselim, row.pl_radelim
    };
    for (double value : errors) write_exo_double(fp, value);
    write_exo_double(fp, row.transiting ? 1 : 0);
    write_exo_double(fp, row.radius_observed ? 1 : 0);
    for (double value : {row.st_age, row.st_ageerr1, row.st_ageerr2, row.st_agelim}) write_exo_double(fp, value);

    write_exo_string(fp, row.companion_aliases);
    write_exo_double(fp, row.catalog_candidate ? 1 : 0);
    fputc('\n', fp);
}

bool CatalogReader::exorow_read_line(FILE* fp, ExoRow& row)
{
    char buffer[2048];
    do
    {
        if (!fgets(buffer, sizeof(buffer), fp)) return false;
    }
    while (buffer[0] == '#');

    char* eol = strchr(buffer, '\n');
    if (eol) *eol = 0;
    eol = strchr(buffer, '\r');
    if (eol) *eol = 0;

    char* cursor = buffer;
    row.pl_name     = normalized_exoplanet_designation(read_exo_string(cursor));
    row.hostname    = normalized_exoplanet_designation(read_exo_string(cursor));
    row.hd_name     = read_exo_string(cursor);
    row.hip_name    = read_exo_string(cursor);
    row.st_spectype = read_exo_string(cursor);

    row.sy_dist      = read_exo_double(cursor);
    row.ra           = read_exo_double(cursor);
    row.dec          = read_exo_double(cursor);
    row.st_lum       = read_exo_double(cursor);
    row.sy_vmag      = read_exo_double(cursor);
    row.st_teff      = read_exo_double(cursor);
    row.st_mass      = read_exo_double(cursor);
    row.st_rad       = read_exo_double(cursor);
    row.st_rotp      = read_exo_double(cursor);
    row.pl_orbincl   = read_exo_double(cursor);
    row.pl_msinij    = read_exo_double(cursor);
    row.pl_msinie    = read_exo_double(cursor);
    row.pl_bmassj    = read_exo_double(cursor);
    row.pl_bmasse    = read_exo_double(cursor);
    row.pl_radj      = read_exo_double(cursor);
    row.pl_rade      = read_exo_double(cursor);
    row.pl_trueobliq = read_exo_double(cursor);
    row.pl_orbtper   = read_exo_double(cursor);
    row.pl_orblper   = read_exo_double(cursor);
    row.pl_tranmid   = read_exo_double(cursor);
    row.pl_orbper    = read_exo_double(cursor);
    row.pl_orbsmax   = read_exo_double(cursor);
    row.pl_orbeccen  = read_exo_double(cursor);
    row.pl_orbinclerr1 = read_exo_double(cursor);
    row.pl_orbinclerr2 = read_exo_double(cursor);
    row.st_met = read_exo_double(cursor);
    row.st_meterr1 = read_exo_double(cursor);
    row.st_meterr2 = read_exo_double(cursor);
    row.st_metratio = read_exo_string(cursor);
    row.st_met_source = read_exo_string(cursor);
    row.pl_bmassprov = read_exo_string(cursor);
    row.pl_bmasseerr1 = read_exo_double(cursor);
    row.pl_bmasseerr2 = read_exo_double(cursor);
    row.pl_bmassjerr1 = read_exo_double(cursor);
    row.pl_bmassjerr2 = read_exo_double(cursor);
    row.pl_radeerr1 = read_exo_double(cursor);
    row.pl_radeerr2 = read_exo_double(cursor);
    row.pl_radjerr1 = read_exo_double(cursor);
    row.pl_radjerr2 = read_exo_double(cursor);
    row.pl_bmasselim = read_exo_double(cursor);
    row.pl_radelim = read_exo_double(cursor);
    row.transiting = read_exo_double(cursor) == 1;
    // Older caches have no explicit radius provenance. A transit still supplies a
    // radius measurement; an RV catalog's populated radius field does not.
    const double radius_flag = read_exo_double(cursor);
    row.radius_observed = row.transiting || radius_flag == 1;
    row.st_age = read_exo_double(cursor);
    row.st_ageerr1 = read_exo_double(cursor);
    row.st_ageerr2 = read_exo_double(cursor);
    row.st_agelim = read_exo_double(cursor);
    row.companion_aliases = read_exo_string(cursor);
    row.catalog_candidate = read_exo_double(cursor) == 1;

    return true;
}

bool CatalogReader::exorow_has_position(const ExoRow& row)
{
    return std::isfinite(row.ra) && row.ra >= 0 && row.ra < 360 &&
           std::isfinite(row.dec) && row.dec >= -90 && row.dec <= 90 &&
           std::isfinite(row.sy_dist) && row.sy_dist > 0;
}

std::map<std::string, ExoRow> CatalogReader::read_exoplanet_host_positions(const char* path)
{
    std::map<std::string, ExoRow> positions;
    std::ifstream input(path);
    if (!input)
    {
        std::cerr << "WARNING: Cannot open exoplanet host positions: " << path << std::endl;
        return positions;
    }

    std::string line;
    while (std::getline(input, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::istringstream fields(line);
        ExoRow position;
        std::getline(fields, position.hostname, '|');
        auto read_number = [&fields]() -> double
        {
            std::string value;
            std::getline(fields, value, '|');
            std::istringstream number(value);
            double result = NAN;
            if (!(number >> result))
            {
                return NAN;
            }
            number >> std::ws;
            return number.eof() ? result : NAN;
        };
        position.ra = read_number();
        position.dec = read_number();
        position.sy_dist = read_number();
        // Optional stellar fields follow the distance interval and Gaia identifier.
        std::string unused;
        for (int i = 0; i < 3; ++i)
        {
            std::getline(fields, unused, '|');
        }
        position.sy_vmag = read_number();
        std::getline(fields, position.st_spectype, '|');
        position.st_teff = read_number();
        position.st_rad = read_number();
        if (position.hostname.empty() || !exorow_has_position(position))
        {
            std::cerr << "WARNING: Invalid exoplanet host position: " << position.hostname << std::endl;
            continue;
        }
        positions.emplace(position.hostname, position);
    }
    return positions;
}

bool CatalogReader::apply_exoplanet_host_position(ExoRow& row, const std::map<std::string, ExoRow>& positions)
{
    if (exorow_has_position(row))
    {
        return false;
    }
    auto match = positions.find(row.hostname);
    if (match == positions.end())
    {
        return false;
    }
    // Keep coordinates and distance together from the same identified source.
    row.ra = match->second.ra;
    row.dec = match->second.dec;
    row.sy_dist = match->second.sy_dist;
    return true;
}

bool CatalogReader::accept_exoplanet_source(json& row, bool from_nasa)
{
    if (rejected_exoplanet_status(row)) return false;
    row["source_catalog"] = from_nasa ? "NASA" : "EU";
    return true;
}

static int metallicity_source_priority(const std::string& source)
{
    if (source == "NASA pscomppars") return 0;
    if (source == "exoplanet.eu") return 1;
    if (source.rfind("XHIP V/137D", 0) == 0) return 2;
    return 3;
}

void CatalogReader::merge_exoplanet_metallicity(json& destination, const json& source)
{
    const auto valid = [](const json& row)
    {
        return row.contains("st_met") && row["st_met"].is_number() &&
            std::isfinite(row["st_met"].get<double>()) &&
            (!row.contains("st_metlim") || row["st_metlim"].is_null() || row["st_metlim"] == 0);
    };
    const auto origin = [](const json& row)
    {
        auto it = row.find("st_met_source");
        return it != row.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    if (!valid(source)) return;
    if (valid(destination) && metallicity_source_priority(origin(destination)) <=
        metallicity_source_priority(origin(source))) return;
    for (const char* key : {"st_met", "st_meterr1", "st_meterr2", "st_metlim", "st_metratio", "st_met_source"})
    {
        destination[key] = source.value(key, json());
    }
}

void CatalogReader::apply_exoplanet_metallicity(const ExoRow& row, Star* host)
{
    if (!host || !std::isfinite(row.st_met)) return;
    if (std::isfinite(host->metallicity) && metallicity_source_priority(host->metallicity_source) <=
        metallicity_source_priority(row.st_met_source)) return;
    host->metallicity = row.st_met;
    host->metallicity_error_upper = std::isfinite(row.st_meterr1) ? fabs(row.st_meterr1) : NAN;
    host->metallicity_error_lower = std::isfinite(row.st_meterr2) ? -fabs(row.st_meterr2) : NAN;
    host->set_metallicity_ratio(row.st_metratio);
    host->metallicity_source = row.st_met_source;
}

struct FixedStellarIdentifiers
{
    int hd = 0, hip = 0;
    std::string gliese, selector;
    char component = 0;
};

static FixedStellarIdentifiers catalog_identifiers(const std::string& name)
{
    using Entries = std::map<std::string, FixedStellarIdentifiers>;
    static std::map<std::string, std::pair<fs::file_time_type, Entries>> cache;
    static std::mutex cache_mutex;
    std::lock_guard<std::mutex> lock(cache_mutex);
    const auto path = fs::absolute("starname.dat");
    std::error_code error;
    const auto modified = fs::last_write_time(path, error);
    if (error) return {};
    auto& stored = cache[path.string()];
    if (stored.second.empty() || stored.first != modified)
    {
        stored.second.clear();
        stored.first = modified;
        std::ifstream input(path);
        std::string line;
        while (std::getline(input, line))
        {
            if (line.empty() || line[0] == '#') continue;
            const auto field = [&](size_t at, size_t length)
            {
                return at < line.size() ? trim(line.substr(at, length)) : std::string();
            };
            FixedStellarIdentifiers record;
            record.hd = atoi(field(25, 7).c_str());
            record.hip = atoi(field(33, 6).c_str());
            record.component = field(39, 1).empty() ? 0 : field(39, 1)[0];
            const auto gliese = field(40, 8);
            if (!gliese.empty()) record.gliese = "GJ " + gliese;
            if (line.size() > 49) record.selector = trim(line.substr(49));
            stored.second[stellar_alias_key(field(0, 25))] = record;
        }
    }
    const auto found = stored.second.find(stellar_alias_key(name));
    return found != stored.second.end() ? found->second : FixedStellarIdentifiers{};
}

Star* CatalogReader::resolve_saved_host(const std::string& name, unsigned int max, ExactStarSearchIndex* lookup)
{
    const int existing = find_object(name.c_str(), true, 9e29, 1, lookup);
    if (existing >= 0) return static_cast<Star*>(cels[existing]);
    // A primary can be stored without its component suffix while a save explicitly names A.
    const std::string query = trim(name);
    if (query.size() > 2 && query.compare(query.size() - 2, 2, " A") == 0)
    {
        const std::string base = query.substr(0, query.size() - 2);
        const int primary = find_object(base.c_str(), true, 9e29, 1, lookup);
        if (primary >= 0)
        {
            Star* star = static_cast<Star*>(cels[primary]);
            if (star->multisys && star->multisys->get_member('A') == star) return star;
        }
    }
    const std::string key = stellar_alias_key(name);
    if (key.empty()) return nullptr;
    for (const char* path : {"catalogs" _FILESLASH "exoplanets_stars.dat", "catalogs" _FILESLASH "exoplanets_planets.dat"})
    {
        FILE* file = fopen(path, "r");
        if (!file) continue;
        ExoRow row;
        bool matched = false;
        while (exorow_read_line(file, row))
        {
            if (key == stellar_alias_key(row.hostname) || key == stellar_alias_key(row.hd_name)
                || key == stellar_alias_key(row.hip_name))
            {
                matched = exorow_has_position(row);
                if (matched) break;
            }
        }
        fclose(file);
        if (!matched) continue;
        // Reserve the terminating null slot, including for arrays smaller than the global limit.
        if (ncelobjs < 0 || static_cast<unsigned int>(ncelobjs) + 1 >= max) return nullptr;
        bool was_new = false;
        Star* host = resolve_or_create_exostar(row, true, &was_new, lookup);
        if (host) host->add_catalog_alias(name);
        return host;
    }
    return nullptr;
}

static Star* match_exoplanet_host_astrometry(const ExoRow& row, uint32_t hd, uint32_t hip, char component,
    ExactStarSearchIndex* lookup)
{
    if (!std::isfinite(row.ra) || !std::isfinite(row.dec) || std::abs(row.dec) > 90
        || !std::isfinite(row.sy_dist) || row.sy_dist <= 0) return nullptr;

    // Without V photometry require a unique, close match in both sky position and distance.
    const bool photometry = std::isfinite(row.sy_vmag) && row.sy_vmag > -30 && row.sy_vmag < 60;
    const double radius = (photometry ? 8.0 : 2.0) / 3600 * fiftyseventh;
    const double ra = row.ra * fiftyseventh, dec = row.dec * fiftyseventh;
    const auto position = Point::from_ra_dec(ra, dec, 1);
    const double distance = row.sy_dist * parsec;
    const auto candidates = lookup ? lookup->sky_candidates(dec, radius) : std::vector<int>();
    const int count = lookup ? static_cast<int>(candidates.size()) : ncelobjs;
    Star* match = nullptr;
    for (int offset = 0; offset < count; ++offset)
    {
        const int index = lookup ? candidates[offset] : offset;
        if (index == 0 || cels[index]->deleted || cels[index]->typeclass() != class_star) continue;
        auto* star = static_cast<Star*>(cels[index]);
        if (!photometry && ((hd && hd != star->HD) || (hip && hip != star->HIP))) continue;
        if (!star->distance_known || !(std::abs(star->distance - distance) <= .15 * distance)
            || !(std::abs(star->declination - dec) <= radius)
            || (hd && star->HD && hd != star->HD) || (hip && star->HIP && hip != star->HIP)) continue;
        const char slot = star->get_component();
        if (component > 'A' ? slot != component : slot > 'A') continue;
        const double magnitude = row.sy_vmag;
        const bool variable_match = star->variability_period > 0 && star->minmag != star->maxmag
            && magnitude >= std::min(star->minmag, star->maxmag) - .25
            && magnitude <= std::max(star->minmag, star->maxmag) + .25;
        if (!photometry && std::abs(star->distance - distance) > .01 * distance) continue;
        if (photometry && !variable_match && !(std::abs(star->apparent_magnitude - magnitude) <= .25)) continue;
        const double separation = (Point::from_ra_dec(star->right_ascension, star->declination, 1) - position).magnitude();
        if (!(separation <= radius)) continue;
        if (match) return nullptr;
        match = star;
    }
    return match;
}

Star* CatalogReader::resolve_or_create_exostar(const ExoRow& source, bool loaded_starsonly, bool* was_new,
    ExactStarSearchIndex *lookup)
{
    alienorum::CatalogLock catalog_lock(catalog_mutex);
    *was_new = false;
    const ExoRow* astrometry = &source;
    ExoRow corrected;
    double audited_distance = NAN;
    // TIC 330795142 and Gaia DR3 695958184271386624.
    if (source.hostname == "TOI-3835" && !(source.sy_dist > 1)) audited_distance = 504.711;
    // Gaia astrometry in CNS5 3103, 2227 and 3191, respectively.
    else if (source.hostname == "G 123-45") audited_distance = 1000 / 84.233427;
    else if (source.hostname == "G 194-47") audited_distance = 1000 / 55.744292;
    else if (source.hostname == "VHS 1256-1257 (AB)") audited_distance = 21.14;
    if (std::isfinite(audited_distance) || source.hostname == "2MASS J0213+3648")
    {
        corrected = source;
        if (std::isfinite(audited_distance)) corrected.sy_dist = audited_distance;
        else
        {
            // The abbreviated 2MASS name denotes J02132062+3648506 (Deacon et al. 2017).
            corrected.ra = 33.3359167;
            corrected.dec = 36.8140556;
        }
        astrometry = &corrected;
    }
    const ExoRow& row = *astrometry;
    std::string hostname = row.hostname;
    // Resolve identities through source identifiers and the shared catalog index.
    Star* host_star = nullptr;
    const auto identifiers = catalog_identifiers(hostname);
    const bool has_component_suffix = hostname.size() > 2 && hostname[hostname.size() - 2] == ' '
        && hostname.back() >= 'A' && hostname.back() <= 'Z';
    const char component = identifiers.component ? identifiers.component : (has_component_suffix ? hostname.back() : 0);
    int HD = 0;
    if (row.hd_name.size() > 2)
    {
        HD = atoi(&(row.hd_name.c_str()[2]));
    }
    if (!HD && hostname.size() >= 3 && hostname[0] == 'H' && hostname[1] == 'D')
    {
        HD = atoi(hostname.c_str() + ((hostname[2] == ' ') ? 3 : 2));
    }
    if (!HD) HD = identifiers.hd;
    if (!host_star && HD > 0 && HD <= MAX_HD && hdcache && hdcache[HD])
    {
        host_star = hdcache[HD];
    }

    int HIP = 0;
    if (row.hip_name.size() > 3)
    {
        HIP = atoi(&(row.hip_name.c_str()[3]));
    }
    if (!HIP && hostname.size() >= 4 && hostname[0] == 'H' && hostname[1] == 'I' && hostname[2] == 'P')
    {
        HIP = atoi(hostname.c_str() + ((hostname[3] == ' ') ? 4 : 3));
    }
    if (!HIP) HIP = identifiers.hip;
    if (!host_star && HIP > 0 && HIP <= MAX_HIP && hipcache && hipcache[HIP])
    {
        host_star = hipcache[HIP];
    }

    // Sparse imports can run without the global numeric lookup arrays.
    for (const std::string& identifier : {HD > 0 ? "HD " + std::to_string(HD) : "",
        HIP > 0 ? "HIP " + std::to_string(HIP) : ""})
    {
        if (host_star || identifier.empty()) continue;
        const int object = find_object(identifier.c_str(), true, 9e29, 1, lookup);
        if (object >= 0) host_star = static_cast<Star*>(cels[object]);
    }
    if (!host_star && !identifiers.gliese.empty())
    {
        int index = find_object(identifiers.gliese.c_str(), true, 9e29, 0, lookup);
        if (index >= 0) host_star = static_cast<Star*>(cels[index]);
    }
    if (!host_star && !identifiers.selector.empty())
    {
        const int index = find_object(identifiers.selector.c_str(), true, 9e29, 1, lookup);
        if (index >= 0) host_star = static_cast<Star*>(cels[index]);
    }
    if (host_star && identifiers.component)
    {
        if (host_star->multisys) host_star = host_star->multisys->get_member(identifiers.component);
        else if (host_star->get_component() != identifiers.component
            && !(identifiers.component == 'A' && !host_star->get_component())) return nullptr;
        if (!host_star) return nullptr;
    }
    if (!host_star)
    {
        // Every source name can already exist in a supplement or saved catalog.
        // Use the shared exact index before any legacy search shortcut.
        const int existing = find_object(hostname.c_str(), true, 9e29, 0, lookup);
        if (existing >= 0 && cels[existing]->typeclass() == class_star)
            host_star = static_cast<Star*>(cels[existing]);
    }
    bool conflicting_aliases = false;
    if (!host_star && !row.companion_aliases.empty())
    {
        // A second designation for a lettered planet also identifies its host.
        // Binary components and numbered candidate signals have different suffixes.
        const auto planet = trim(row.pl_name);
        if (planet.size() > 2 && planet[planet.size() - 2] == ' '
            && planet.back() >= 'b' && planet.back() <= 'z')
        {
            int match = -1;
            std::istringstream aliases(row.companion_aliases);
            for (std::string alias; std::getline(aliases, alias, '#');)
            {
                alias = trim(alias);
                if (alias.size() <= 2 || alias[alias.size() - 2] != ' ' || alias.back() != planet.back())
                    continue;
                const auto host_alias = alias.substr(0, alias.size() - 2);
                const int candidate = find_object(host_alias.c_str(), true, 9e29, 0, lookup);
                if (candidate < 0) continue;
                if (match >= 0 && match != candidate)
                {
                    conflicting_aliases = true;
                    break;
                }
                match = candidate;
            }
            if (!conflicting_aliases && match >= 0) host_star = static_cast<Star*>(cels[match]);
        }
    }
    if (!host_star)
    {
        if (loaded_starsonly || worth_searching(hostname))
        {

            int i = find_object(hostname.c_str(), true, 9e29, lookup ? 1 : 3, lookup);
            if (i > 0)
            {
                host_star = (Star*)cels[i];
            }
            else
            {
                // Check if trailing component letter was present, e.g. "HD 100655 A" -> "HD 100655"
                if (has_component_suffix)
                {
                    std::string base_host = hostname.substr(0, hostname.size() - 2);
                    int bi = find_object(base_host.c_str(), true, 9e29, lookup ? 1 : 3, lookup);
                    if (bi > 0 && cels[bi]->typeclass() == class_star)
                    {
                        auto* base = static_cast<Star*>(cels[bi]);
                        if (base->multisys) host_star = base->multisys->get_member(component);
                        else if (component == 'A') host_star = base;
                    }
                }
            }
        }
        else
        {
            for (int i = 1; !host_star && (i <= 10); i++)
            {
                int j = ncelobjs - i;
                if (j < 0)
                {
                    continue;
                }
                if (cels[j]->type == star && !strcmp(cels[j]->name, hostname.c_str()))
                {
                    host_star = (Star*)cels[j];
                }
            }
        }
    }

    if (!host_star && !conflicting_aliases) host_star = match_exoplanet_host_astrometry(row, HD, HIP, component, lookup);

    // If the star doesn't exist, instantiate it
    if (!host_star)
    {
        if (ncelobjs >= MAX_CELOBJS)
        {
            return nullptr;
        }
        bool star_exists = false;

        host_star = new Star();
        host_star->type = star;
        host_star->cenobj = host_star;
        snprintf(host_star->name, sizeof(host_star->name), "%s", hostname.c_str());
        host_star->namelen = strlen(host_star->name);

        // Fill in fields the search relies on.
        size_t name_len = strlen(host_star->name);
        if (name_len >= 3 && strncmp(host_star->name, "GJ ", 3) == 0)
        {
            strncpy(host_star->Gliese, host_star->name, sizeof(host_star->Gliese) - 1);
            host_star->Gliese[sizeof(host_star->Gliese) - 1] = '\0';
        }
        else if (name_len >= 3 && strncmp(host_star->name, "HD ", 3) == 0)
        {
            host_star->HD = atoi(&host_star->name[3]);
            if (host_star->HD <= MAX_HD)
            {
                if (hdcache && hdcache[host_star->HD])
                {
                    delete host_star;
                    host_star = hdcache[host_star->HD];
                    star_exists = true;
                }
            }
        }
        else if (name_len >= 4 && strncmp(host_star->name, "HIP ", 4) == 0)
        {
            host_star->HIP = atoi(&host_star->name[4]);
            if (host_star->HIP <= MAX_HIP)
            {
                if (hipcache && hipcache[host_star->HIP])
                {
                    delete host_star;
                    host_star = hipcache[host_star->HIP];
                    star_exists = true;
                }
            }
        }

        double sy_dist = isnan(row.sy_dist) ? 0 : row.sy_dist * parsec;
        double ra  = isnan(row.ra)  ? 0 : row.ra  * fiftyseventh;
        double dec = isnan(row.dec) ? 0 : row.dec * fiftyseventh;

        // Physical properties from row
        if (row.st_spectype.size())
        {
            strcpy(host_star->spectral_type, row.st_spectype.c_str());
            if (!host_star->BV_color)
            {
                host_star->BV_color = Star::interpolate_mseq_BV(Star::get_mseqidx_from_sptyp(host_star->spectral_type));
            }
        }

        if (!isnan(row.st_teff))
        {
            host_star->temperature = row.st_teff;
            host_star->estimate_BV(host_star->temperature);
        }

        if (!isnan(row.st_mass))
        {
            host_star->mass = row.st_mass * solar_mass;
        }

        if (!isnan(row.st_rad))
        {
            host_star->volumetric_mean_radius = row.st_rad * solar_radius;
        }

        if (!isnan(row.st_rotp))
        {
            host_star->sidereal_rotational_period = row.st_rotp * oneday;
        }

        if (host_star->is_white_dwarf() && (!(host_star->volumetric_mean_radius > 0) ||
            !std::isfinite(host_star->volumetric_mean_radius))) host_star->estimate_radius();

        // Position and distance
        if (exorow_has_position(row))
        {
            host_star->distance = sy_dist;
            host_star->right_ascension = ra;
            host_star->declination = dec;
            host_star->update_location(simnow);
            host_star->distance_known = true;
        }
        else if (ra && dec && !isnan(row.st_lum) && !isnan(row.sy_vmag) && row.sy_vmag < 1e203)
        {
            host_star->right_ascension = ra;
            host_star->declination = dec;
        }
        else
        {
            std::cerr << "WARNING: Missing ra/dec or distance for " << hostname << std::endl;
            delete host_star;
            return nullptr;
        }

        // Apparent magnitude from row if present
        bool has_row_vmag = (!isnan(row.sy_vmag) && row.sy_vmag > -30.0 && row.sy_vmag < 60.0);
        if (has_row_vmag)
        {
            host_star->apparent_magnitude = row.sy_vmag;
        }

        // Absolute magnitude
        if (!isnan(row.st_lum))
        {
            double lum = pow(10.0, row.st_lum);
            if (lum > 0)
            {
                double m_bol = 4.74 - log(lum) / log(magnbase);
                double teff = (host_star->temperature > 0) ? host_star->temperature : sun_temp;
                host_star->absolute_magnitude = m_bol - Star::bolometric_correction(teff);
            }
        }
        else if (has_row_vmag && host_star->distance > 0)
        {
            // Case B: st_lum missing, but observed apparent magnitude and distance are known (e.g. K2-106).
            // Compute true absolute magnitude from distance modulus.
            double intrinsic_brightness = pow(magnbase, -host_star->apparent_magnitude) * pow(fmax(AU, host_star->distance) / parsec / 10.0, 2);
            host_star->absolute_magnitude = -log(intrinsic_brightness) * invlogmagnbase;
        }
        else if (host_star->volumetric_mean_radius > 0 && host_star->temperature > 0)
        {
            // Case C: Neither st_lum nor sy_vmag is known (e.g. K2-151 B), but radius and temperature are known.
            // Calculate luminosity via Stefan-Boltzmann: L = (R/R_sun)^2 * (T/T_sun)^4
            double r_sun = host_star->volumetric_mean_radius / solar_radius;
            double t_ratio = host_star->temperature / sun_temp;
            double lum = r_sun * r_sun * pow(t_ratio, 4.0);
            if (lum > 0)
            {
                double m_bol = 4.74 - log(lum) / log(magnbase);
                host_star->absolute_magnitude = m_bol - Star::bolometric_correction(host_star->temperature);
            }
        }
        else
        {
            // Case D: Fall back to expected main sequence magnitude based on spectral type / temp
            host_star->absolute_magnitude = host_star->expected_main_sequence_absmag();
            if (isinf(host_star->absolute_magnitude) || isnan(host_star->absolute_magnitude) || host_star->absolute_magnitude > 50.0)
            {
                host_star->absolute_magnitude = 10.0;
            }
        }

        // Complete apparent magnitude or distance if one was missing
        if (!has_row_vmag)
        {
            host_star->apparent_magnitude_estimated = true;
            if (host_star->distance > 0 && !isinf(host_star->absolute_magnitude) && !isnan(host_star->absolute_magnitude))
            {
                host_star->apparent_magnitude = host_star->absolute_magnitude + 5.0 * (log10(fmax(AU, host_star->distance) / (parsec * 10.0)));
            }
            else
            {
                host_star->apparent_magnitude = 11.0;
            }
        }

        if (host_star->distance <= 0)
        {
            host_star->distance = host_star->distance_from_magnitudes(host_star->apparent_magnitude, host_star->absolute_magnitude);
            host_star->update_location(simnow);
        }

        if (!star_exists)
        {
            append_cel(host_star);
            if (lookup) lookup->add(host_star->seqno, *host_star);
            // Publish lookup pointers only after position validation succeeds.
            if (host_star->HD > 0 && host_star->HD <= MAX_HD && hdcache)
            {
                hdcache[host_star->HD] = host_star;
            }
            if (host_star->HIP > 0 && host_star->HIP <= MAX_HIP && hipcache)
            {
                hipcache[host_star->HIP] = host_star;
            }
        }
        *was_new = !star_exists;
    }

    if (!isnan(row.st_mass) && host_star->mass <= 0)
    {
        host_star->mass = row.st_mass * solar_mass;
    }
    if (!isnan(row.st_rad) && host_star->volumetric_mean_radius <= 0)
    {
        host_star->volumetric_mean_radius = row.st_rad * solar_radius;
    }
    if (row.st_spectype.size() && !host_star->spectral_type[0])
    {
        strcpy(host_star->spectral_type, row.st_spectype.c_str());
        if (!host_star->BV_color)
        {
            host_star->BV_color = Star::interpolate_mseq_BV(Star::get_mseqidx_from_sptyp(host_star->spectral_type));
        }
    }
    if (!isnan(row.st_rotp) && host_star->sidereal_rotational_period <= 0)
    {
        host_star->sidereal_rotational_period = row.st_rotp * oneday;
    }

    if (host_star->is_white_dwarf() && (!(host_star->volumetric_mean_radius > 0) ||
        !std::isfinite(host_star->volumetric_mean_radius))) host_star->estimate_radius();
    apply_stellar_abundances(host_star);
    if (!host_star->stellar_age.is_object() && std::isfinite(row.st_age) && row.st_age >= 0)
    {
        host_star->stellar_age = {{"value_gyr", row.st_age}, {"source", "NASA_pscomppars"},
            {"estimated", std::isfinite(row.st_agelim) && row.st_agelim != 0}};
        if (std::isfinite(row.st_ageerr1)) host_star->stellar_age["upper_gyr"] = row.st_age + fabs(row.st_ageerr1);
        if (std::isfinite(row.st_ageerr2)) host_star->stellar_age["lower_gyr"] = row.st_age - fabs(row.st_ageerr2);
        if (std::isfinite(row.st_agelim) && row.st_agelim != 0) host_star->stellar_age["limit"] = row.st_agelim;
    }
    if (host_star && !identifiers.gliese.empty() && !host_star->Gliese[0])
    {
        snprintf(host_star->Gliese, sizeof(host_star->Gliese), "%s", identifiers.gliese.c_str());
    }
    // Retain every source identity on the resolved object, including existing hosts.
    for (const auto& alias : {hostname, row.hd_name, row.hip_name}) host_star->add_catalog_alias(alias);
    if (!host_star->HD && HD > 0 && HD <= MAX_HD) host_star->HD = HD;
    if (!host_star->HIP && HIP > 0 && HIP <= MAX_HIP) host_star->HIP = HIP;
    if (hdcache && host_star->HD > 0 && host_star->HD <= MAX_HD && !hdcache[host_star->HD])
    {
        hdcache[host_star->HD] = host_star;
    }
    if (hipcache && host_star->HIP > 0 && host_star->HIP <= MAX_HIP && !hipcache[host_star->HIP])
    {
        hipcache[host_star->HIP] = host_star;
    }
    if (lookup) lookup->add(host_star->seqno, *host_star);
    return host_star;
}

void CatalogReader::apply_exoplanet_environment(Planet& planet, const std::string& designation)
{
    if (!exoplanet_environments_loaded)
    {
        exoplanet_environments_loaded = true;
        std::ifstream input("exoname.dat");
        constexpr std::string_view prefix = "#@environment ";
        for (std::string line; std::getline(input, line);)
        {
            if (line.compare(0, 6, "#@env ") == 0)
            {
                // Byte offsets from the fixed-width environment columns.
                const auto column = [&](size_t start, size_t end = std::string::npos)
                {
                    return start < line.size() ? trim(line.substr(start, end - start)) : std::string();
                };
                const auto key = exoplanet_status_key(column(9, 27));
                if (key.empty()) continue;
                json record = json::object();
                const auto type = column(27, 44);
                if (!type.empty()) record["surface_type"] = type;
                const auto pressure_text = numeric_text(column(44, 60));
                const bool airless = pressure_text == "airless";
                double pressure = 0;
                if (airless || (parse_numeric_value(pressure_text, pressure) && pressure >= 0))
                {
                    record["surface_pressure_pa"] = pressure;
                    record["pressure_model"] = {
                        {"status", "estimated"},
                        {"basis", airless ? "airless_surface_observation_scenario" : "catalog_estimate"},
                        {"source", column(60, 108)}};
                }
                const auto interior = column(108, 120);
                if (!interior.empty())
                    record["bulk_composition"] = {
                        {"basis", interior == "iron_poor" ? "mass_radius_consistent_with_iron_poor_rock" : interior},
                        {"source", column(120, 156)}};
                const auto rock = column(156, 172);
                const auto source = column(172);
                if (!rock.empty())
                    record["surface_geology"] = {
                        {"model", rock == "ultramafic" ? "fresh_ultramafic_volcanic_plains" : rock},
                        {"status", "inferred"}, {"source", source}};
                else if (!source.empty())
                    record["atmosphere_observations"] = {{"composition_status", "unconstrained"}, {"source", source}};
                // Preserve the established terrain for catalogs that omit the texture seed column.
                if (key == "trappist1b") record["texture_seed"] = 1928101567;
                if (key == "trappist1c") record["texture_seed"] = 842310441;
                exoplanet_environments.emplace(key, std::move(record));
                continue;
            }
            if (line.compare(0, prefix.size(), prefix) != 0) continue;
            const auto separator = line.find('|', prefix.size());
            if (separator == std::string::npos) continue;
            const std::string payload = trim(line.substr(separator + 1).c_str());
            json record;
            if (!payload.empty() && payload.front() == '{')
            {
                // Accept catalogs written before the environment columns were introduced.
                record = json::parse(payload, nullptr, false);
            }
            else
            {
                std::istringstream columns(payload);
                std::string fields[13];
                for (auto& field : fields)
                {
                    std::getline(columns, field, '|');
                    field = trim(field.c_str());
                }
                record = json::object();
                if (!fields[1].empty()) record["surface_type"] = fields[1];
                for (auto* number : {&fields[0], &fields[2]})
                {
                    if (!number->empty() && number->back() == '?') number->pop_back();
                    *number = trim(number->c_str());
                }
                try
                {
                    size_t end = 0;
                    const int seed = std::stoi(fields[0], &end);
                    if (end == fields[0].size() && seed > 0) record["texture_seed"] = seed;
                }
                catch (const std::exception&) { }
                try
                {
                    size_t end = 0;
                    const double pressure = std::stod(fields[2], &end);
                    if (end == fields[2].size() && std::isfinite(pressure))
                        record["surface_pressure_pa"] = pressure;
                }
                catch (const std::exception&) { }
                const auto read_group = [&](const char* group, size_t first,
                                            std::initializer_list<const char*> keys)
                {
                    for (const char* key : keys)
                    {
                        const auto& field = fields[first++];
                        if (!field.empty()) record[group][key] = field;
                    }
                };
                read_group("pressure_model", 3, {"status", "basis", "source"});
                read_group("bulk_composition", 6, {"basis", "source"});
                read_group("surface_geology", 8, {"model", "status", "source"});
                read_group("atmosphere_observations", 11, {"composition_status", "source"});
            }
            if (!record.is_object()) continue;
            const auto key = exoplanet_status_key(trim(line.substr(prefix.size(), separator - prefix.size()).c_str()));
            if (!key.empty()) exoplanet_environments.emplace(key, std::move(record));
        }
    }
    const auto found = exoplanet_environments.find(exoplanet_status_key(designation));
    if (found == exoplanet_environments.end()) return;
    const auto& record = found->second;
    const auto seed = record.find("texture_seed");
    if (seed != record.end() && seed->is_number_integer())
        planet.rnd_seed = seed->get<int>();
    for (const char* key : {"bulk_composition", "atmosphere_observations"})
    {
        const auto evidence = record.find(key);
        if (evidence != record.end() && evidence->is_object()) planet.classification_evidence[key] = *evidence;
    }
    const auto geology = record.find("surface_geology");
    if (geology != record.end() && geology->is_object()) planet.surface_geology = *geology;
    if (record.value("surface_type", json()) == "rocky")
    {
        planet.type = rocky;
        planet.lock_type = true;
    }
    const auto pressure = record.find("surface_pressure_pa");
    const auto model = record.find("pressure_model");
    if (pressure == record.end() || !pressure->is_number() || model == record.end() || !model->is_object()) return;
    const double pascals = pressure->get<double>();
    if (!std::isfinite(pascals) || pascals < 0) return;
    auto* atmosphere = planet.ensure_atmosphere();
    atmosphere->surface_pressure = pascals;
    atmosphere->ensure_composition();
    atmosphere->pressure_model = *model;
    atmosphere->pressure_model["lock_pressure"] = true;
}

bool CatalogReader::add_exoplanet_from_row(const ExoRow& row, Star* host_star, std::map<int, std::vector<int>>& planet_celids, unsigned int& result, ExactStarSearchIndex* lookup)
{
    alienorum::CatalogLock catalog_lock(catalog_mutex);
    const double jupiter_masses = std::isfinite(row.pl_bmassj) ? row.pl_bmassj : row.pl_bmasse / exo_jupiter_to_earth_mass;
    Star* detached_planet = nullptr;
    if (jupiter_masses >= 1 && jupiter_masses <= 13 && lookup)
    {
        // A cold companion can have entered the stellar census before its orbit
        // and mass were identified. Retire that duplicate after adding the planet.
        std::string compact = row.pl_name;
        compact.erase(std::remove(compact.begin(), compact.end(), ' '), compact.end());
        std::string binary_alias = row.pl_name;
        if (binary_alias.size() >= 5 && binary_alias.back() >= 'b' && binary_alias.back() <= 'z')
        {
            if (binary_alias.compare(binary_alias.size() - 5, 4, " AB ") == 0)
                binary_alias.replace(binary_alias.size() - 5, 4, " (AB) ");
            else if (binary_alias.size() >= 7 && binary_alias.compare(binary_alias.size() - 7, 6, " (AB) ") == 0)
                binary_alias.replace(binary_alias.size() - 7, 6, " AB ");
        }
        for (const std::string& name : {row.pl_name, compact, binary_alias})
        {
            for (const int index : lookup->candidates(name.c_str()))
            {
                if (cels[index] == host_star || cels[index]->typeclass() != class_star) continue;
                auto* companion = static_cast<Star*>(cels[index]);
                const bool matching_census_mass = brown_catalog_component(*companion)
                    && fabs(companion->mass / jupiter_mass - jupiter_masses) < .1 * jupiter_masses;
                if ((!companion->orbit || (matching_census_mass && companion->orbit->center == host_star))
                    && !companion->deleted
                    && !companion->user_added && !companion->user_edited
                    && (matching_census_mass || stellar_regime(companion) == regime_substellar)
                    && exoplanet_status_key(companion->name) == exoplanet_status_key(name))
                {
                    detached_planet = companion;
                    break;
                }
            }
            if (detached_planet) break;
        }
    }
    // Exact body aliases can identify a stellar companion already loaded by another catalog.
    // The import-wide index keeps this independent of the size of the stellar catalog.
    if (!detached_planet && !row.companion_aliases.empty())
    {
        std::unique_ptr<ExactStarSearchIndex> local_lookup;
        if (!lookup)
        {
            local_lookup = std::make_unique<ExactStarSearchIndex>();
            lookup = local_lookup.get();
        }
        std::istringstream aliases(row.companion_aliases);
        std::string alias;
        while (std::getline(aliases, alias, '#'))
        {
            const int index = find_object(trim(alias).c_str(), true, 9e29, 0, lookup);
            if (index < 0 || !cels[index] || cels[index] == host_star
                || stellar_regime(cels[index]) != regime_substellar) continue;
            Star* companion = static_cast<Star*>(cels[index]);
            companion->add_catalog_alias(row.pl_name);
            companion->add_catalog_alias(alias);
            if (!(companion->mass > 0) && row.pl_bmassj > 0)
                companion->mass = row.pl_bmassj*exo_jupiter_to_earth_mass*earth_mass;
            if (!(companion->volumetric_mean_radius > 0) && row.pl_radj > 0)
                companion->volumetric_mean_radius = row.pl_radj*exo_jupiter_to_earth_radius*exo_earth_radius_m;
            estimate_brown_rotation(companion);
            lookup->add(index, *companion);
            return false;
        }
    }
    // 2. Instantiate and fill target Planet properties
    Planet* new_planet = new Planet();
    new_planet->catalog_designation = row.pl_name;
    new_planet->catalog_candidate = row.catalog_candidate;
    snprintf(new_planet->name, sizeof(new_planet->name), "%s", row.pl_name.c_str());
    new_planet->cenobj = (host_star && host_star->cenobj) ? host_star->cenobj : host_star;

    double inclination = accepted_exoplanet_inclination(row.pl_orbincl * fiftyseventh);
    if (row.pl_orbincl == 90.0 && !row.transiting) inclination = 0;
    new_planet->transiting = row.transiting;

    double pl_mass = 0, pl_msini = 0;
    bool pl_massknown = false, pl_msini_known = false, pl_radknown = false;
    if (!isnan(row.pl_msinij))
    {
        new_planet->mass = row.pl_msinij * exo_jupiter_to_earth_mass * earth_mass;
        pl_msini_known = true;
        pl_msini = new_planet->mass;
        new_planet->msini = pl_msini;
    }
    else if (!isnan(row.pl_msinie))
    {
        new_planet->mass = row.pl_msinie * earth_mass;
        pl_msini_known = true;
        pl_msini = new_planet->mass;
        new_planet->msini = pl_msini;
    }

    if (!isnan(row.pl_bmassj))
    {
        new_planet->mass = row.pl_bmassj * exo_jupiter_to_earth_mass * earth_mass;
        new_planet->mass_error_upper = row.pl_bmassjerr1 * exo_jupiter_to_earth_mass * earth_mass;
        new_planet->mass_error_lower = row.pl_bmassjerr2 * exo_jupiter_to_earth_mass * earth_mass;
        pl_massknown = true;
        pl_mass = new_planet->mass;
    }
    else if (!isnan(row.pl_bmasse))
    {
        new_planet->mass = row.pl_bmasse * earth_mass;
        new_planet->mass_error_upper = row.pl_bmasseerr1 * earth_mass;
        new_planet->mass_error_lower = row.pl_bmasseerr2 * earth_mass;
        pl_massknown = true;
        pl_mass = new_planet->mass;
    }

    if (!isnan(row.pl_radj))
    {
        new_planet->volumetric_mean_radius = row.pl_radj * exo_jupiter_to_earth_radius * exo_earth_radius_m;
        new_planet->radius_error_upper = row.pl_radjerr1 * exo_jupiter_to_earth_radius * exo_earth_radius_m;
        new_planet->radius_error_lower = row.pl_radjerr2 * exo_jupiter_to_earth_radius * exo_earth_radius_m;
        pl_radknown = true;
    }
    else if (!isnan(row.pl_rade))
    {
        new_planet->volumetric_mean_radius = row.pl_rade * exo_earth_radius_m;
        new_planet->radius_error_upper = row.pl_radeerr1 * exo_earth_radius_m;
        new_planet->radius_error_lower = row.pl_radeerr2 * exo_earth_radius_m;
        pl_radknown = true;
    }

    new_planet->inclination_error_upper = row.pl_orbinclerr1 * fiftyseventh;
    new_planet->inclination_error_lower = row.pl_orbinclerr2 * fiftyseventh;

    // 3. Allocate and map the planetary Orbit data structure
    Orbit* orb = new_planet->orbit = new Orbit();
    orb->center = host_star;
    orb->center_name = host_star->name;
    orb->host_spin_orbit_angle = row.pl_trueobliq * fiftyseventh;

    double pl_tranmid=0, pl_orbtper=0, pl_orblper=0;

    // Subtract light travel time to get true epochs.
    const double light_days = host_star->distance / (speed_of_light * oneday);
    if (!isnan(row.pl_orbtper)) pl_orbtper = row.pl_orbtper - light_days;
    if (!isnan(row.pl_orblper)) pl_orblper = row.pl_orblper;
    if (!isnan(row.pl_tranmid)) pl_tranmid = row.pl_tranmid - light_days;

    if (!isnan(row.pl_orbper))
    {
        orb->period = row.pl_orbper * oneday;
        orb->period_source = Orbit::Source::catalog;
    }
    if (!isnan(row.pl_orbsmax))
    {
        orb->semimajor_axis = row.pl_orbsmax * AU;
        orb->axis_source = Orbit::Source::catalog;
    }
    if (!isnan(row.pl_orbeccen))
    {
        orb->eccentricity = row.pl_orbeccen;
        orb->eccentricity_source = Orbit::Source::catalog;
    }
    else orb->eccentricity_source = Orbit::Source::assumed;

    if (orb->period == 0 && orb->semimajor_axis > 0)
    {
        orb->compute_period(new_planet->mass);
    }
    else if (orb->semimajor_axis == 0 && orb->period > 0)
    {
        orb->compute_semimajor_axis(new_planet->mass);
    }

    orb->inclination = inclination;
    orb->heliocentric_inclination = inclination;

    if (pl_orblper)
    {
        orb->arg_periapsis = pl_orblper * fiftyseventh;
    }
    if (pl_orbtper)
    {
        orb->epoch = new_planet->epoch = pl_orbtper;
        orb->mean_anomaly = 0;
    }
    else if (pl_tranmid)
    {
        orb->epoch = new_planet->epoch = pl_tranmid;
        orb->epoch_is_transit = true;
        set_transit_phase(*new_planet);
    }

    for (const int h : host_star->pl_indices)
    {
        if (!cels[h] || !cels[h]->orbit) continue;
        if (fabs(cels[h]->orbit->period - orb->period) < 0.15 * fmin(cels[h]->orbit->period, orb->period)
            && fabs(cels[h]->orbit->semimajor_axis - orb->semimajor_axis) < 0.15 * fmin(cels[h]->orbit->semimajor_axis, orb->semimajor_axis)
            )
        {
            if (orb->inclination && !cels[h]->orbit->inclination) cels[h]->orbit->inclination = orb->inclination;
            if (orb->arg_periapsis && !cels[h]->orbit->arg_periapsis) cels[h]->orbit->arg_periapsis = orb->arg_periapsis;
            if ((pl_orbtper || pl_tranmid) && (pl_orbtper || cels[h]->orbit->epoch == J2000
                || cels[h]->orbit->epoch_is_transit))
            {
                cels[h]->orbit->epoch = orb->epoch;
                cels[h]->orbit->mean_anomaly = orb->mean_anomaly;
                cels[h]->orbit->epoch_is_transit = orb->epoch_is_transit;
            }
            delete new_planet;
            return false;             // Skip adding a duplicate planet.
            // std::cerr << "WARNING: " << row.pl_name << " is too similar to " << cels[h]->name << "; possible duplicate." << std::endl;
            // break;
        }
    }

    new_planet->update_location(simnow);

    // 4. Run automated estimation/classification fallbacks provided in class declarations.
    // Can the reported "true" mass be trusted, or should it be recomputed from msini using the
    // star's own disk/rotation inclination? A pl_mass that just equals msini (or msini/sin i) is
    // the archive relabelling msini rather than an independent measurement -- recompute those.
    const double mass_consistency_tolerance = 0.10;
    bool mass_untrustworthy = false;
    if (pl_msini_known)
    {
        if (!pl_massknown)
        {
            mass_untrustworthy = true;
        }
        else
        {
            double expected_mass = inclination ? (pl_msini / sin(inclination)) : pl_msini;
            bool consistent = fabs(pl_mass - expected_mass) <= mass_consistency_tolerance * expected_mass;
            mass_untrustworthy = (expected_mass < (earth_mass*4200)) && (inclination ? !consistent : consistent);
        }
    }

    if (mass_untrustworthy)
    {
        double st_incl = inclination;
        if (!st_incl && host_star->has_disk && host_star->disk_heliocen_inclination)
        {
            st_incl = host_star->disk_heliocen_inclination;
        }
        else if (!st_incl && host_star->rot_heliocen_incl)
        {
            st_incl = host_star->rot_heliocen_incl;
        }

        if (sin(st_incl) >= 0.1)
        {
            new_planet->mass = pl_msini / sin(st_incl);
            std::cout << "Mass of " << new_planet->name << " computed at " << (new_planet->mass / earth_mass)
                      << " m(Earth) based on system inclination " << (st_incl * fiftyseven) << std::endl;
            pl_massknown = true;
        }
    }

    new_planet->mass_evidence = pl_massknown ? PlanetMeasurement::observed
        : pl_msini_known ? PlanetMeasurement::minimum : PlanetMeasurement::unknown;
    if (row.pl_bmassprov == "M-R relationship" || row.pl_bmassprov == "Msin(i)/sin(i)"
        || (mass_untrustworthy && pl_massknown))
        new_planet->mass_evidence = PlanetMeasurement::estimated;
    else if (row.pl_bmassprov == "Msini") new_planet->mass_evidence = PlanetMeasurement::minimum;
    new_planet->radius_evidence = !pl_radknown ? PlanetMeasurement::unknown
        : row.transiting || row.radius_observed ? PlanetMeasurement::observed : PlanetMeasurement::estimated;
    if (std::isfinite(row.pl_bmasselim) && row.pl_bmasselim != 0)
        new_planet->mass_evidence = row.pl_bmasselim > 0 ? PlanetMeasurement::minimum : PlanetMeasurement::estimated;
    if (std::isfinite(row.pl_radelim) && row.pl_radelim != 0) new_planet->radius_evidence = PlanetMeasurement::estimated;
    new_planet->radius_estimate_supplied = pl_radknown && new_planet->radius_evidence == PlanetMeasurement::estimated;
    observations::attach(*new_planet, row.pl_name, row.pl_orbper, row.ra, row.dec);
    new_planet->classify(new_planet->is_in_con_HZ(), (pl_massknown || pl_msini_known)
        && (pl_radknown || new_planet->radius_evidence == PlanetMeasurement::observed));

    apply_exoplanet_environment(*new_planet, row.pl_name);
    new_planet->estimate_albedo_and_absmagn();
    observations::photometry(*new_planet);
    new_planet->set_color_from_type(new_planet->is_in_con_HZ());
    new_planet->setup_atm_ring_props(true);

    // Append planet object to global array
    append_cel(new_planet);
    if (detached_planet)
    {
        if (detached_planet->multisys) detached_planet->multisys->remove_member(detached_planet);
        for (int index = 0; cels[index]; ++index)
        {
            auto* object = cels[index];
            if (object->cenobj == detached_planet) object->cenobj = new_planet->cenobj;
            if (object->orbit && object->orbit->center == detached_planet)
            {
                object->orbit->center = new_planet;
                object->orbit->center_name = new_planet->name;
            }
        }
        detached_planet->deleted = true;
    }
    result++;

    planet_celids[host_star->seqno].push_back(new_planet->seqno);
    return true;
}

void CatalogReader::merge_exoplanet_solution(json& destination, const json& source)
{
    json measurements = json::array();
    const auto remember = [&](const json& row)
    {
        const json entries = row.value("source_measurements", json::array());
        if (entries.is_array() && !entries.empty())
        {
            for (const auto& entry : entries)
                if (std::find(measurements.begin(), measurements.end(), entry) == measurements.end()) measurements.push_back(entry);
        }
        else
        {
            json entry = row;
            entry.erase("source_measurements");
            if (std::find(measurements.begin(), measurements.end(), entry) == measurements.end()) measurements.push_back(entry);
        }
    };
    remember(destination);
    remember(source);
    merge_exoplanet_metallicity(destination, source);
    // Prefer a coherent archive solution over a composite assembled from unrelated epochs.
    // Keep every original row so later reconciliation can compare measurements by source.
    if (source.value("source_catalog", "") == "NASA")
    {
        for (const std::string family : {"pl_orb", "pl_bmass", "pl_msini", "pl_rad", "pl_tran"})
        {
            bool supplied = false;
            for (const auto& field : source.items())
                if (field.key().rfind(family, 0) == 0 && !field.value().is_null()) supplied = true;
            if (!supplied) continue;
            std::vector<std::string> keys;
            for (const auto& field : destination.items())
                if (field.key().rfind(family, 0) == 0) keys.push_back(field.key());
            for (const auto& key : keys) destination.erase(key);
            for (const auto& field : source.items())
                if (field.key().rfind(family, 0) == 0) destination[field.key()] = field.value();
        }
        destination["solution_source"] = "NASA";
    }
    for (const auto& field : source.items())
    {
        if (field.key() == "source_measurements" || field.key().rfind("st_met", 0) == 0) continue;
        if (!field.value().is_null() && (!destination.contains(field.key()) || destination[field.key()].is_null()))
            destination[field.key()] = field.value();
    }
    const auto disposition = source.find("planet_status");
    if (source.value("pl_controv_flag", json()) == 1 ||
        (disposition != source.end() && disposition->is_string() &&
            exoplanet_status_key(disposition->get_ref<const std::string&>()) == "controversial"))
        destination["pl_controv_flag"] = 1;
    if (disposition != source.end() && disposition->is_string()
        && exoplanet_status_key(disposition->get_ref<const std::string&>()) == "confirmed")
        destination["planet_status"] = *disposition;
    destination["source_measurements"] = std::move(measurements);
}

void CatalogReader::dedup_planets(json& planets_array)
{
    if (!planets_array.is_array() || planets_array.empty())
    {
        return;
    }
    normalize_uncertain_numbers(planets_array);

    auto get_sma = [](const json& item) -> double
    {
        if (item.contains("pl_orbsmax") && item["pl_orbsmax"].is_number())
        {
            double v = item["pl_orbsmax"].get<double>();
            if (v > 0)
            {
                return v;
            }
        }
        if (item.contains("pl_orbper") && item["pl_orbper"].is_number())
        {
            double p = item["pl_orbper"].get<double>();
            if (p > 0)
            {
                double per_yr = p / 365.25;
                double st_m = (item.contains("st_mass") && item["st_mass"].is_number()) ? item["st_mass"].get<double>() : 1.0;
                if (st_m <= 0)
                {
                    st_m = 1.0;
                }
                return cbrt(st_m * per_yr * per_yr);
            }
        }
        return 0.0;
    };

    // Preserve catalog identities even when orbital measurements are absent.
    json pruned_array = json::array();
    for (auto& item : planets_array)
    {
        std::string pl_name = item.value("pl_name", "");
        std::string hostname = item.value("hostname", "");
        if (pl_name.empty() || hostname.empty())
        {
            continue;
        }
        if (pl_name.rfind("Exocomet", 0) == 0)
        {
            continue;
        }
        pruned_array.push_back(std::move(item));
    }
    planets_array = std::move(pruned_array);

    struct PlanetCandidate
    {
        size_t orig_idx;
        double ra;
        double dec;
        bool has_coords;
        double per;
        double sma;
        std::string comp;
        std::string letter;
        std::string hostname;
        std::string pl_name;
        std::string norm_h;
    };

    auto extract_comp = [](const std::string& pl_name, const std::string& host) -> std::string
    {
        for (const std::string& s : {pl_name, host})
        {
            if (s.find("(AB)") != std::string::npos || s.find("(ab)") != std::string::npos ||
                s.find("(Ab)") != std::string::npos || s.find("(aB)") != std::string::npos)
            {
                return "AB";
            }
            size_t ab_pos = s.find("AB");
            while (ab_pos != std::string::npos)
            {
                bool prev_b = (ab_pos == 0 || s[ab_pos - 1] == ' ' || s[ab_pos - 1] == '(');
                bool next_b = (ab_pos + 2 == s.length() || s[ab_pos + 2] == ' ' || s[ab_pos + 2] == ')');
                if (prev_b && next_b)
                {
                    return "AB";
                }
                ab_pos = s.find("AB", ab_pos + 1);
            }
        }

        auto check_str = [](const std::string& s, bool is_pl) -> char
        {
            if (s.empty())
            {
                return 0;
            }
            for (char c : {'A', 'B', 'C', 'D'})
            {
                std::string spaced = std::string(" ") + c;
                size_t pos = s.find(spaced);
                while (pos != std::string::npos)
                {
                    size_t nxt = pos + spaced.length();
                    if (nxt == s.length() || s[nxt] == ' ')
                    {
                        return c;
                    }
                    if (is_pl)
                    {
                        if (s[nxt] >= 'b' && s[nxt] <= 'z')
                        {
                            if (nxt + 1 == s.length() || s[nxt + 1] == ' ')
                            {
                                return c;
                            }
                        }
                        else if (s[nxt] == ' ' && nxt + 1 < s.length() && s[nxt + 1] >= 'b' && s[nxt + 1] <= 'z')
                        {
                            if (nxt + 2 == s.length() || s[nxt + 2] == ' ')
                            {
                                return c;
                            }
                        }
                    }
                    pos = s.find(spaced, pos + 1);
                }
            }
            if (s.length() >= 2 && s[s.length() - 2] == ' ' && s.back() >= 'A' && s.back() <= 'D')
            {
                return s.back();
            }
            return 0;
        };

        char c = check_str(host, false);
        if (c)
        {
            return std::string(1, c);
        }
        c = check_str(pl_name, true);
        if (c)
        {
            return std::string(1, c);
        }
        return "";
    };

    auto extract_let = [](const std::string& name) -> std::string
    {
        for (char sep : {' ', '-'})
        {
            size_t pos = name.rfind(sep);
            if (pos != std::string::npos && pos + 1 < name.length())
            {
                std::string tail = name.substr(pos + 1);
                bool lower = true;
                for (char c : tail)
                {
                    if (!std::islower(c))
                    {
                        lower = false;
                        break;
                    }
                }
                if (lower && !tail.empty())
                {
                    return tail;
                }
            }
        }
        if (!name.empty() && std::islower(name.back()))
        {
            return std::string(1, name.back());
        }
        return "";
    };

    auto normalize_host = [](const std::string& host) -> std::string
    {
        std::string h = host;
        while (!h.empty() && (h.back() == ' ' || h.back() == '\t'))
        {
            h.pop_back();
        }
        if (h.length() >= 2 && h[h.length() - 2] == ' ' && h.back() >= 'A' && h.back() <= 'D')
        {
            h = h.substr(0, h.length() - 2);
            while (!h.empty() && (h.back() == ' ' || h.back() == '\t'))
            {
                h.pop_back();
            }
        }
        std::string res;
        for (char c : h)
        {
            if (c != ' ' && c != '-')
            {
                res += std::tolower(c);
            }
        }
        return res;
    };

    size_t n = planets_array.size();
    std::vector<PlanetCandidate> candidates(n);
    for (size_t i = 0; i < n; ++i)
    {
        const auto& item = planets_array[i];
        candidates[i].orig_idx = i;
        candidates[i].has_coords = false;
        candidates[i].ra = 0.0;
        candidates[i].dec = 0.0;
        if (item.contains("ra") && item["ra"].is_number() &&
            item.contains("dec") && item["dec"].is_number())
        {
            candidates[i].ra = item["ra"].get<double>();
            candidates[i].dec = item["dec"].get<double>();
            candidates[i].has_coords = true;
        }
        candidates[i].hostname = item.value("hostname", "");
        candidates[i].norm_h = normalize_host(candidates[i].hostname);
        candidates[i].pl_name = item.value("pl_name", "");
        candidates[i].per = (item.contains("pl_orbper") && item["pl_orbper"].is_number()) ? item["pl_orbper"].get<double>() : 0.0;
        candidates[i].sma = get_sma(item);
        candidates[i].comp = extract_comp(candidates[i].pl_name, candidates[i].hostname);
        candidates[i].letter = extract_let(candidates[i].pl_name);
    }

    auto is_single_comp = [](const std::string& c) -> bool
    {
        return c == "A" || c == "B" || c == "C" || c == "D";
    };

    const auto compatible_components = [&](size_t first, size_t second)
    {
        const auto& a = candidates[first].comp;
        const auto& b = candidates[second].comp;
        return !(is_single_comp(a) && is_single_comp(b) && a != b)
            && !((a == "AB" && b == "B") || (a == "B" && b == "AB"));
    };
    const auto same_host_region = [&](size_t first, size_t second)
    {
        const auto& a = candidates[first];
        const auto& b = candidates[second];
        if (!compatible_components(first, second)) return false;
        if (!a.norm_h.empty() && a.norm_h == b.norm_h) return true;
        if (!a.has_coords || !b.has_coords || fabs(a.dec - b.dec) > .025) return false;
        double ra = fabs(a.ra - b.ra);
        if (ra > 180) ra = 360 - ra;
        return hypot(ra * cos((a.dec + b.dec) * .5 * fiftyseventh), a.dec - b.dec) <= .025;
    };
    const auto cross_source_orbit_match = [&](size_t first, size_t second)
    {
        const double a = candidates[first].per, b = candidates[second].per;
        const std::string provider_a = planets_array[first].value("source_catalog", "");
        const std::string provider_b = planets_array[second].value("source_catalog", "");
        if (a <= 0 || b <= 0 || provider_a.empty() || provider_b.empty() || provider_a == provider_b) return false;
        const double difference = fabs(a - b) / std::max(a, b);
        if (difference > .18) return false;
        // Different letter schemes can describe the same orbit. Each must be the
        // other's closest period from the other provider, so tightly packed real
        // planets are not collapsed just because their periods are similar.
        for (size_t other = 0; other < n; ++other)
        {
            if (other == first || other == second || candidates[other].per <= 0) continue;
            const double period = candidates[other].per;
            const std::string provider = planets_array[other].value("source_catalog", "");
            if (provider == provider_b && same_host_region(first, other)
                && fabs(a - period) / std::max(a, period) < difference) return false;
            if (provider == provider_a && same_host_region(second, other)
                && fabs(b - period) / std::max(b, period) < difference) return false;
        }
        return true;
    };

    std::vector<size_t> coord_indices;
    coord_indices.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        if (candidates[i].has_coords)
        {
            coord_indices.push_back(i);
        }
    }
    std::sort(coord_indices.begin(), coord_indices.end(), [&](size_t a, size_t b)
    {
        return candidates[a].dec < candidates[b].dec;
    });

    std::vector<bool> removed(n, false);

    // 1. Spatial matching among coordinate-bearing planets
    size_t n_coords = coord_indices.size();
    for (size_t i = 0; i < n_coords; ++i)
    {
        size_t idx1 = coord_indices[i];
        if (removed[idx1])
        {
            continue;
        }

        double dec1 = candidates[idx1].dec;
        double ra1 = candidates[idx1].ra;

        for (size_t j = i + 1; j < n_coords; ++j)
        {
            size_t idx2 = coord_indices[j];
            if (candidates[idx2].dec - dec1 > 0.04)
            {
                break;
            }
            if (removed[idx2])
            {
                continue;
            }

            double cosdec = cos((dec1 + candidates[idx2].dec) * 0.5 * fiftyseventh);
            double d_ra_deg = fabs(ra1 - candidates[idx2].ra);
            if (d_ra_deg > 180.0)
            {
                d_ra_deg = 360.0 - d_ra_deg;
            }
            double d_ra = d_ra_deg * cosdec;
            if (d_ra > 0.04)
            {
                continue;
            }

            double dist_arcsec = hypot(d_ra, candidates[idx2].dec - dec1) * 3600.0;
            if (dist_arcsec > 90.0)
            {
                continue;
            }

            // Stellar companion protection:
            // If binary member A vs member B, DO NOT merge!
            if (is_single_comp(candidates[idx1].comp) && is_single_comp(candidates[idx2].comp) &&
                candidates[idx1].comp != candidates[idx2].comp)
            {
                continue;
            }
            if ((candidates[idx1].comp == "AB" && candidates[idx2].comp == "B") ||
                (candidates[idx1].comp == "B" && candidates[idx2].comp == "AB"))
            {
                continue;
            }

            // Planet letter protection: 'b' vs 'c'
            const bool same_orbit_across_sources = cross_source_orbit_match(idx1, idx2);
            if (!same_orbit_across_sources && !candidates[idx1].letter.empty() && !candidates[idx2].letter.empty() &&
                candidates[idx1].letter != candidates[idx2].letter)
            {
                continue;
            }

            // Orbit match check:
            bool orbit_match = false;
            double per1 = candidates[idx1].per, per2 = candidates[idx2].per;
            double sma1 = candidates[idx1].sma, sma2 = candidates[idx2].sma;
            if (per1 > 0 && per2 > 0)
            {
                double max_p = std::max(per1, per2);
                if (max_p > 0 && fabs(per1 - per2) / max_p <= 0.18)
                {
                    orbit_match = true;
                }
            }
            if (!orbit_match && (per1 <= 0 || per2 <= 0) && sma1 > 0 && sma2 > 0)
            {
                double max_s = std::max(sma1, sma2);
                if (max_s > 0 && fabs(sma1 - sma2) / max_s <= 0.18)
                {
                    orbit_match = true;
                }
            }

            if (orbit_match)
            {
                auto& p1_json = planets_array[idx1];
                const auto& p2_json = planets_array[idx2];
                merge_exoplanet_solution(p1_json, p2_json);
                merge_exoplanet_metallicity(p1_json, p2_json);
                for (auto& [key, val] : p2_json.items())
                {
                    if (key.rfind("st_met", 0) == 0) continue;
                    if ((key == "pl_orbinclerr1" || key == "pl_orbinclerr2") &&
                        p1_json.contains("pl_orbincl") && !p1_json["pl_orbincl"].is_null() &&
                        p1_json["pl_orbincl"] != p2_json.value("pl_orbincl", json())) continue;
                    if (!val.is_null())
                    {
                        if (!p1_json.contains(key) || p1_json[key].is_null())
                        {
                            p1_json[key] = val;
                        }
                    }
                }
                if (candidates[idx1].per <= 0 && per2 > 0)
                {
                    candidates[idx1].per = per2;
                }
                if (candidates[idx1].sma <= 0 && sma2 > 0)
                {
                    candidates[idx1].sma = sma2;
                }
                removed[idx2] = true;
            }
        }
    }

    // 2. Same-host matching for planets where coordinates might be missing,
    // grouped by normalized hostname
    std::unordered_map<std::string, std::vector<size_t>> by_host;
    for (size_t i = 0; i < n; ++i)
    {
        if (removed[i])
        {
            continue;
        }
        if (!candidates[i].norm_h.empty())
        {
            by_host[candidates[i].norm_h].push_back(i);
        }
    }

    for (auto& [hname, indices] : by_host)
    {
        if (indices.size() < 2)
        {
            continue;
        }
        for (size_t i = 0; i < indices.size(); ++i)
        {
            size_t idx1 = indices[i];
            if (removed[idx1])
            {
                continue;
            }
            for (size_t j = i + 1; j < indices.size(); ++j)
            {
                size_t idx2 = indices[j];
                if (removed[idx2])
                {
                    continue;
                }

                if (is_single_comp(candidates[idx1].comp) && is_single_comp(candidates[idx2].comp) &&
                    candidates[idx1].comp != candidates[idx2].comp)
                {
                    continue;
                }
                if ((candidates[idx1].comp == "AB" && candidates[idx2].comp == "B") ||
                    (candidates[idx1].comp == "B" && candidates[idx2].comp == "AB"))
                {
                    continue;
                }
                const bool same_orbit_across_sources = cross_source_orbit_match(idx1, idx2);
                if (!same_orbit_across_sources && !candidates[idx1].letter.empty() && !candidates[idx2].letter.empty() &&
                    candidates[idx1].letter != candidates[idx2].letter)
                {
                    continue;
                }

                bool orbit_match = false;
                double per1 = candidates[idx1].per, per2 = candidates[idx2].per;
                double sma1 = candidates[idx1].sma, sma2 = candidates[idx2].sma;
                if (per1 > 0 && per2 > 0)
                {
                    double max_p = std::max(per1, per2);
                    if (max_p > 0 && fabs(per1 - per2) / max_p <= 0.18)
                    {
                        orbit_match = true;
                    }
                }
                if (!orbit_match && (per1 <= 0 || per2 <= 0) && sma1 > 0 && sma2 > 0)
                {
                    double max_s = std::max(sma1, sma2);
                    if (max_s > 0 && fabs(sma1 - sma2) / max_s <= 0.18)
                    {
                        orbit_match = true;
                    }
                }

                if (orbit_match)
                {
                    auto& p1_json = planets_array[idx1];
                    const auto& p2_json = planets_array[idx2];
                    merge_exoplanet_solution(p1_json, p2_json);
                    merge_exoplanet_metallicity(p1_json, p2_json);
                    for (auto& [key, val] : p2_json.items())
                    {
                        if (key.rfind("st_met", 0) == 0) continue;
                        if ((key == "pl_orbinclerr1" || key == "pl_orbinclerr2") &&
                            p1_json.contains("pl_orbincl") && !p1_json["pl_orbincl"].is_null() &&
                            p1_json["pl_orbincl"] != p2_json.value("pl_orbincl", json())) continue;
                        if (!val.is_null())
                        {
                            if (!p1_json.contains(key) || p1_json[key].is_null())
                            {
                                p1_json[key] = val;
                            }
                        }
                    }
                    if (candidates[idx1].per <= 0 && per2 > 0)
                    {
                        candidates[idx1].per = per2;
                    }
                    if (candidates[idx1].sma <= 0 && sma2 > 0)
                    {
                        candidates[idx1].sma = sma2;
                    }
                    removed[idx2] = true;
                }
            }
        }
    }

    // Identity can survive a large revision of the fitted orbit. Do this after
    // orbital matching, which resolves catalogs that assign different letters.
    const auto providers = [](const json& row)
    {
        std::set<std::string> result;
        for (const auto& original : row.value("source_measurements", json::array({row})))
        {
            const std::string provider = original.value("source_catalog", "");
            if (!provider.empty()) result.insert(provider);
        }
        return result;
    };
    std::unordered_map<std::string, std::vector<size_t>> identities;
    for (size_t i = 0; i < n; ++i)
    {
        if (removed[i] || candidates[i].letter.size() != 1) continue;
        const std::string key = exoplanet_status_key(candidates[i].pl_name);
        auto& matches = identities[key];
        bool merged = false;
        for (const size_t previous : matches)
        {
            if (!same_host_region(previous, i)) continue;
            const auto a = providers(planets_array[previous]), b = providers(planets_array[i]);
            if (a.empty() || b.empty()) continue;
            bool shared_provider = false;
            for (const auto& provider : a) if (b.count(provider)) shared_provider = true;
            // A provider listing both identities is evidence for separate bodies,
            // even if another catalog gives those bodies the same display name.
            if (shared_provider) continue;
            merge_exoplanet_solution(planets_array[previous], planets_array[i]);
            removed[i] = true;
            merged = true;
            break;
        }
        if (!merged) matches.push_back(i);
    }

    json new_array = json::array();
    for (size_t i = 0; i < n; ++i)
    {
        if (!removed[i])
        {
            new_array.push_back(std::move(planets_array[i]));
        }
    }
    planets_array = std::move(new_array);

    // Sort by host name and then by sma
    std::sort(planets_array.begin(), planets_array.end(), [get_sma](const json& a, const json& b)
    {
        if (a.contains("hostname") && b.contains("hostname")
            && a["hostname"].is_string() && b["hostname"].is_string()
            && a["hostname"] != b["hostname"]
            )
        {
            return a["hostname"] < b["hostname"];
        }

        double sma_a = get_sma(a);
        double sma_b = get_sma(b);
        if (sma_a != sma_b)
        {
            return sma_a < sma_b;
        }

        return false;
    });
    for (auto& planet : planets_array) reconcile_exoplanet_physical_values(planet);
}

unsigned int CatalogReader::load_exoplanets_from_tap(bool stars_only)
{
    unsigned int result = 0;
    bool do_download = true;
    std::map<int, std::vector<int>> planet_celids;
    static bool loaded_starsonly = false;
    ExactStarSearchIndex host_lookup = []()
    {
        alienorum::CatalogLock catalog_lock(catalog_mutex);
        return ExactStarSearchIndex();
    }();

    const char* exocache = "catalogs/exoplanets.json";
    const char* nasa_cache = "catalogs/exoplanets_nasa.json";
    const char* eu_cache = "catalogs/exoplanets_eu.json";
    const auto status_catalog = [&](const char* path) -> const json&
    {
        const auto saved = exoplanet_status_catalogs.find(path);
        if (saved != exoplanet_status_catalogs.end()) return saved->second;
        std::ifstream input(path);
        return exoplanet_status_catalogs.emplace(path,
            input ? read_exoplanet_status_catalog(input, true) : json()).first->second;
    };
    const auto valid_source = [](const json& rows)
    {
        return rows.is_array() && !rows.empty() && std::all_of(rows.begin(), rows.end(), [](const json& row)
        {
            return row.is_object() && row.contains("pl_name") && row["pl_name"].is_string()
                && row.contains("hostname") && (row["hostname"].is_string() || row["hostname"].is_null());
        });
    };
    const auto recent_source = [&](const char* path)
    {
        std::error_code error;
        const auto modified = fs::last_write_time(path, error);
        if (error || fs::file_time_type::clock::now() - modified >= std::chrono::hours(24)) return false;
        return valid_source(status_catalog(path));
    };
    const char* derived_cache = stars_only ? "catalogs/exoplanets_stars.dat" : "catalogs/exoplanets_planets.dat";
    const char* position_catalog = "catalogs/exoplanet_host_positions.dat";
    const auto host_positions = read_exoplanet_host_positions(position_catalog);

    std::stringstream lmss;
    lmss << "Loading exoplanets from NASA and EXOplanet.eu...";
    mtx.lock();
    loading_msg = lmss.str();
    mtx.unlock();

    // Legacy installations use the combined cache age. Independent source snapshots
    // override it so a successful provider cannot conceal a stale failed provider.
    const auto cache_now = fs::file_time_type::clock::now();
    for (const char* path : {exocache, "catalogs/exoplanets_stars.dat", "catalogs/exoplanets_planets.dat"})
    {
        std::error_code error;
        if (!fs::is_regular_file(path, error)) continue;
        const auto modified = fs::last_write_time(path, error);
        if (!error && cache_now - modified < std::chrono::hours(24)) do_download = false;
    }
    if (file_exists(nasa_cache) || file_exists(eu_cache))
    {
        do_download = !recent_source(nasa_cache) || !recent_source(eu_cache);
        // Recover a combined catalog after an interrupted merge or a removed cache.
        std::error_code error;
        const auto combined_time = fs::last_write_time(exocache, error);
        if (error) do_download = true;
        for (const char* path : {nasa_cache, eu_cache})
        {
            const auto modified = fs::last_write_time(path, error);
            if (!error && modified > combined_time) do_download = true;
        }
    }
    if (radio_silence)
    {
        do_download = false;
    }

    ExoplanetRejections rejections;
    json eu_candidates = json::array();
    const char* confirmations = "catalogs/exoplanet_confirmations_eu.json";
    json confirmed_rows = json::array();
    const auto add_rejection_links = [&](const json& rows, const std::string& provider = std::string())
    {
        if (rows.is_array()) for (const auto& row : rows) rejections.add(row, provider);
    };
    for (const auto& source : std::vector<std::pair<std::string, std::string>>
        {
            {confirmations, "https://exoplanet.eu/catalog/csv/"},
            {"catalogs/exoplanet_rejections_nasa.json", "https://exoplanetarchive.ipac.caltech.edu/docs/removed_targets.html"},
            {"catalogs/exoplanet_rejections_eu.json", "https://exoplanet.eu/catalog/csv/?query_f=planet_status%3D%22retracted%22+or+planet_status%3D%22false+positive%22+or+planet_status%3D%22candidate%22+or+planet_status%3D%22unconfirmed%22+or+planet_status%3D%22controversial%22"}
        })
    {
        std::ifstream input(source.first);
        json statuses = input ? catalog_records(json::parse(input, nullptr, false)) : json();
        const auto valid_statuses = [](const json& rows)
        {
            return rows.is_array() && std::all_of(rows.begin(), rows.end(), [](const json& row)
            {
                return row.is_object() && row.contains("pl_name") && row["pl_name"].is_string()
                    && row.contains("planet_status") && row["planet_status"].is_string();
            });
        };
        std::error_code error;
        const auto modified = fs::last_write_time(source.first, error);
        const bool expired = error || !valid_statuses(statuses)
            || fs::file_time_type::clock::now() - modified >= std::chrono::hours(24);
        if (!radio_silence && !exoplanet_tap_attempted && expired && !abort_load)
        {
            json fresh;
            if (fetch_stellar_catalog_json(source.second, "", fresh) && valid_statuses(fresh) && !abort_load)
            {
                statuses = std::move(fresh);
                const std::string temporary = source.first + ".tmp";
                std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
                write_catalog_json(output, statuses);
                output.close();
                if (output && !abort_load) replace_exoplanet_cache(temporary, source.first);
                fs::remove(temporary, error);
                do_download = true;
            }
            else if (!abort_load)
                std::cerr << "Planet status refresh failed; retaining saved classifications: " << source.second << std::endl;
        }
        add_rejection_links(statuses);
        if (source.first == confirmations && valid_statuses(statuses))
            confirmed_rows = std::move(statuses);
        if (source.first == "catalogs/exoplanet_rejections_eu.json" && valid_statuses(statuses))
        {
            for (auto& row : statuses)
            {
                bool valid = false;
                if (tentative_exoplanet_status(row))
                    exorow_from_json(row, &valid);
                if (valid) eu_candidates.push_back(std::move(row));
            }
        }
    }
    if (abort_load) return 0;
    add_rejection_links(status_catalog(exocache));
    add_rejection_links(status_catalog(nasa_cache), "NASA");
    add_rejection_links(status_catalog(eu_cache), "EU");
    add_rejection_links(exoplanet_tap_catalog);
    rejections.resolve();

    // Derived caches also expire when the host positions change.
    bool derived_cache_valid = file_exists(derived_cache) &&
                               (!file_exists(confirmations) ||
                                fs::last_write_time(derived_cache) >= fs::last_write_time(confirmations)) &&
                               (!file_exists(exocache) || file_age(derived_cache) <= file_age(exocache) + 60) &&
                               (!file_exists(position_catalog) ||
                                fs::last_write_time(derived_cache) >= fs::last_write_time(position_catalog));

    bool reconcile_saved_sources = false;
    if (file_exists(derived_cache))
    {
        std::ifstream cache_header(derived_cache);
        std::string version;
        std::getline(cache_header, version);
        reconcile_saved_sources = (version == "# EXO_TRANSIT8" || version == "# EXO_TRANSIT9")
            && valid_source(status_catalog(nasa_cache)) && valid_source(status_catalog(eu_cache));
        derived_cache_valid = derived_cache_valid && (version == "# EXO_TRANSIT10" || (version == "# EXO_TRANSIT7"
            && !file_exists(exocache) && !file_exists(nasa_cache) && !file_exists(eu_cache)));
    }

    if (exoplanet_tap_attempted || !exoplanet_tap_catalog.empty())
    {
        do_download = false;
    }

    if (!do_download && derived_cache_valid && exoplanet_tap_catalog.empty())
    {
        mtx.lock();
        loading_msg = std::string("Loading exoplanets from cache...");
        mtx.unlock();

        FILE* fp = fopen(derived_cache, "rb");
        if (fp)
        {
            ExoRow row;
            int addedexo = 0;
            Star* last_host_star = nullptr;
            std::string last_hostname;

            while (exorow_read_line(fp, row))
            {
                if (rejections.excludes({{"pl_name", row.pl_name}, {"alt_target_name", row.companion_aliases}})) continue;
                alienorum::CatalogLock catalog_lock(catalog_mutex);
                if (abort_load)
                {
                    break;
                }
                if (ncelobjs >= MAX_CELOBJS)
                {
                    break;
                }

                Star* host_star = nullptr;
                bool was_new = false;

                if (!row.hostname.empty() && row.hostname == last_hostname && last_host_star)
                {
                    host_star = last_host_star;
                }
                else
                {
                    host_star = resolve_or_create_exostar(row, loaded_starsonly, &was_new, &host_lookup);
                    last_host_star = host_star;
                    last_hostname = row.hostname;
                }

                if (!host_star)
                {
                    continue;
                }
                apply_exoplanet_metallicity(row, host_star);
                if (stars_only)
                {
                    continue;
                }
                if (add_exoplanet_from_row(row, host_star, planet_celids, result, &host_lookup))
                {
                    addedexo++;
                }
                if (!(addedexo & 0x7f))
                {
                    loading_msg = std::string("Loaded ") + std::to_string(addedexo) + std::string(" exoplanets from cache...");
                }
            }
            fclose(fp);

            if (abort_load)
            {
                return result;
            }
            apply_exoplanet_names(planet_celids, &host_lookup);
            if (stars_only)
            {
                loaded_starsonly = true;
            }
            return result;
        }
    }

    std::string readBufferNASA;
    std::string readBufferEU;
    json planets_array = exoplanet_tap_catalog;

    if (radio_silence) do_download = false;

    if ((do_download && !radio_silence) || (reconcile_saved_sources && planets_array.empty()))
    {
        exoplanet_tap_attempted = true;
        // Share cancellation, response limits, and alternate HTTP-method support.
        auto fetch_tap = [&](const std::string& url, std::string& out_buffer) -> bool
        {
            out_buffer.clear();
            json response;
            const size_t separator = url.find('?');
            if (!fetch_stellar_catalog_json(url, "", response) &&
                (separator == std::string::npos || !fetch_stellar_catalog_json(
                    url.substr(0, separator), url.substr(separator + 1), response))) return false;
            if (abort_load) return false;
            if (response.is_object() && response.contains("metadata") && !response.contains("columns"))
                response["columns"] = response["metadata"];
            if (response.is_array())
            {
                if (response.empty() || response.size() >= 20000) return false;
                for (const auto& row : response)
                {
                    if (!row.is_object() || !row.contains("pl_name") || !row["pl_name"].is_string() ||
                        !row.contains("hostname") || (!row["hostname"].is_string() && !row["hostname"].is_null())) return false;
                }
            }
            else if (response.is_object() && response.contains("data") && response["data"].is_array() &&
                response.contains("columns") && response["columns"].is_array())
            {
                const auto& columns = response["columns"];
                if (columns.empty() || response["data"].empty() || response["data"].size() >= 20000) return false;
                for (const auto& column : columns)
                {
                    if (!column.is_object() || !column.contains("name") || !column["name"].is_string()) return false;
                }
                for (const auto& row : response["data"])
                {
                    if (!row.is_array() || row.size() != columns.size()) return false;
                }
                json rows = json::array();
                for (const auto& values : response["data"])
                {
                    json row = json::object();
                    for (size_t i = 0; i < columns.size(); ++i)
                        row[columns[i]["name"].get<std::string>()] = values[i];
                    if (!row.contains("pl_name") || !row["pl_name"].is_string() ||
                        !row.contains("hostname") || (!row["hostname"].is_string() && !row["hostname"].is_null())) return false;
                    rows.push_back(std::move(row));
                }
                response = std::move(rows);
            }
            else return false;
            for (auto& row : response)
            {
                for (const char* key : {"hostname", "hd_name", "hip_name", "alt_target_name", "st_spectype",
                    "discoverymethod", "detection_type", "koi_disposition", "planet_status", "st_metratio"})
                {
                    if (row.contains(key) && row[key].is_null()) row[key] = "";
                }
            }
            out_buffer = response.dump();
            return true;
        };

        // 1. Fetch NASA Data
        std::string nasa_url = "https://exoplanetarchive.ipac.caltech.edu/TAP/sync?maxrec=20000&query="
                               "select+pl_name,hostname,hd_name,hip_name,pl_controv_flag,tran_flag,discoverymethod,pl_orbper,pl_orbsmax,pl_orbeccen,pl_orbincl,pl_orbinclerr1,pl_orbinclerr2,pl_orblper,pl_orbtper,pl_tranmid,"
                               "pl_bmasse,pl_bmasseerr1,pl_bmasseerr2,pl_bmasselim,pl_bmassj,pl_bmassjerr1,pl_bmassjerr2,pl_bmassprov,"
                               "pl_msinij,pl_msinie,pl_rade,pl_radeerr1,pl_radeerr2,pl_radelim,pl_radj,pl_radjerr1,pl_radjerr2,pl_trueobliq,"
                               "st_mass,st_rad,sy_dist,ra,dec,sy_vmag,st_spectype,st_teff,st_lum,st_rotp,st_age,st_ageerr1,st_ageerr2,st_agelim,st_met,st_meterr1,st_meterr2,st_metlim,st_metratio+"
                               "from+pscomppars+order+by+pl_name+asc&format=json";

        if (!radio_silence && !recent_source(nasa_cache) && !fetch_tap(nasa_url, readBufferNASA))
        {
            std::cerr << "NASA TAP Query failed." << std::endl;
        }

        // 2. Fetch exoplanet.eu Data via PADC VESPA TAP
        // ADQL column aliasing maps EU's schema directly onto NASA's nomenclature.
        std::string eu_url = "http://voparis-tap-planeto.obspm.fr/tap/sync?"
                             "request=doQuery&lang=ADQL&format=json&maxrec=20000&query="
                             "select+target_name+as+pl_name,alt_target_name,star_name+as+hostname,detection_type,"
                             "period+as+pl_orbper,semi_major_axis+as+pl_orbsmax,eccentricity+as+pl_orbeccen,inclination+as+pl_orbincl,"
                             "periastron+as+pl_orblper,t_peri+as+pl_orbtper,"
                             "mass+as+pl_bmassj,mass_sin_i+as+pl_msinij,radius+as+pl_radj,"
                             "ra,dec,star_distance+as+sy_dist,mag_v+as+sy_vmag,"
                             "star_mass+as+st_mass,star_radius+as+st_rad,star_teff+as+st_teff,star_spec_type+as+st_spectype,"
                             "star_metallicity+as+st_met,%27%5BFe%2FH%5D%27+as+st_metratio+"
                             "from+exoplanet.epn_core+where+publication_status=%27Published+in+a+refereed+paper%27+order+by+target_name+asc";

        if (!radio_silence && !recent_source(eu_cache) && !fetch_tap(eu_url, readBufferEU))
        {
            std::cerr << "Exoplanet.eu TAP Query failed." << std::endl;
        }

        if (abort_load) return 0;
        // Retain independent source snapshots so a failed service never blocks
        // fresh data from the other service or erases its own older measurements.
        json legacy;
        {
            std::ifstream input(exocache);
            if (input) legacy = json::parse(input, nullptr, false);
        }
        const auto source_buffer = [&](const char* path, const char* provider, std::string& buffer)
        {
            if (!buffer.empty())
            {
                const std::string temporary = std::string(path) + ".tmp";
                std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
                const json rows = json::parse(buffer, nullptr, false);
                if (rows.is_array()) write_catalog_json(output, rows);
                else output.setstate(std::ios::failbit);
                output.close();
                if (output && !abort_load)
                {
                    replace_exoplanet_cache(temporary, path);
                    exoplanet_status_catalogs.erase(path);
                }
                std::error_code error;
                fs::remove(temporary, error);
                return;
            }
            std::ifstream input(path);
            json saved = input ? catalog_records(json::parse(input, nullptr, false)) : json();
            if (!valid_source(saved))
            {
                saved = json::array();
                if (legacy.is_array())
                    for (const auto& row : legacy)
                    {
                        const json originals = row.value("source_measurements", json::array({row}));
                        for (const auto& original : originals)
                            if (original.value("source_catalog", "") == provider) saved.push_back(original);
                    }
            }
            if (!saved.empty()) buffer = saved.dump();
        };
        source_buffer(nasa_cache, "NASA", readBufferNASA);
        source_buffer(eu_cache, "EU", readBufferEU);
        if (!readBufferNASA.empty()) add_rejection_links(json::parse(readBufferNASA, nullptr, false), "NASA");
        if (!readBufferEU.empty()) add_rejection_links(json::parse(readBufferEU, nullptr, false), "EU");
        rejections.resolve();

        try
        {
            // Utility lambdas for string parsing
            auto normalize_name = [](std::string name) -> std::string
            {
                const char* cstr = name.c_str();
                const int namelen = name.size();
                std::string name1 = name;

                // Match if star is component A, e.g. ups And Ab matches ups And b, or ups And A b matches ups And b.
                if (namelen > 3)
                {
                    const char last1 = cstr[namelen - 1], last2 = cstr[namelen - 2], last3 = cstr[namelen - 3];
                    if (last1 >= 'b' && last1 <= 'z' && last2 == 'A' && last3 == ' ')
                    {
                        name1 = name.substr(0, namelen - 2) + std::string(1, last1);
                    }
                }
                if (namelen > 4)
                {
                    const char last1 = cstr[namelen - 1], last2 = cstr[namelen - 2], last3 = cstr[namelen - 3], last4 = cstr[namelen - 4];
                    if (last1 >= 'b' && last1 <= 'z' && last2 == ' ' && last3 == 'A' && last4 == ' ')
                    {
                        name1 = name.substr(0, namelen - 4) + " " + std::string(1, last1);
                    }
                }

                std::string res;
                for (char c : name1)
                {
                    if (c != ' ' && c != '-') res += std::tolower(c);
                }
                return res;
            };

            auto extract_letter = [](const std::string& name) -> std::string
            {
                size_t pos = name.find_last_of(" -");
                if (pos != std::string::npos && pos + 1 < name.length())
                {
                    std::string tail = name.substr(pos + 1);
                    bool lower = true;
                    for (char c : tail) if (!std::islower(c)) lower = false;
                    if (lower && !tail.empty()) return tail;
                }
                if (!name.empty() && std::islower(name.back())) return std::string(1, name.back());
                return "";
            };

            auto extract_cat_num = [](const std::string& str, const std::string& prefix) -> int
            {
                std::string upper = str;
                for (char& c : upper) c = std::toupper(c);
                size_t pos = upper.find(prefix);
                if (pos == std::string::npos) return -1;
                pos += prefix.length();
                while (pos < upper.length() && !std::isdigit(upper[pos])) pos++;
                if (pos == upper.length()) return -1;
                return std::stoi(upper.substr(pos));
            };

            std::unordered_map<std::string, std::string> primary_keys; // Maps aliases -> canonical target
            std::unordered_map<std::string, json> merged_planets;

            // Unified processing pipeline
            auto register_planet = [&](const json& item, bool from_nasa)
            {
                json litem = item;
                if (rejections.excludes(litem) || !accept_exoplanet_source(litem, from_nasa))
                {
                    return;
                }
                if (from_nasa && (!litem.contains("planet_status") || litem["planet_status"].is_null()))
                    litem["planet_status"] = "Confirmed";
                litem["st_met_source"] = from_nasa ? "NASA pscomppars" : "exoplanet.eu";
                std::string pl_name = litem.value("pl_name", "");
                if (pl_name.empty()) return;
                std::string hostname = litem.value("hostname", "");
                if (pl_name.rfind("HD ", 0) == 0)
                {
                    int id = std::max(extract_cat_num(hostname, "HD"), extract_cat_num(pl_name, "HD"));
                    if (id > 0 && id <= MAX_HD && hdcache && hdcache[id] && hdcache[id]->Gliese[0])
                    {
                        hostname = hdcache[id]->Gliese;
                        pl_name = hostname + " " + extract_letter(pl_name);
                        litem["pl_name"] = pl_name;
                        litem["hostname"] = hostname;
                    }
                }
                else if (pl_name.rfind("HIP ", 0) == 0)
                {
                    int id = std::max(extract_cat_num(hostname, "HIP"), extract_cat_num(pl_name, "HIP"));
                    if (id > 0 && id <= MAX_HIP && hipcache && hipcache[id] && hipcache[id]->Gliese[0])
                    {
                        hostname = hipcache[id]->Gliese;
                        pl_name = hostname + " " + extract_letter(pl_name);
                        litem["pl_name"] = pl_name;
                        litem["hostname"] = hostname;
                    }
                }

                std::string norm = normalize_name(pl_name);
                std::string letter = extract_letter(pl_name);
                std::string target_key = norm;

                // 1. Resolve Aliases (HD / HIP / Name)

                if (primary_keys.count(norm))
                {
                    target_key = primary_keys[norm];
                }
                else
                {
                    if (litem.contains("alt_target_name") && litem["alt_target_name"].is_string())
                    {
                        std::string alt_str = litem.value("alt_target_name", "");
                        std::stringstream ss(alt_str);
                        std::string item_token;
                        while (std::getline(ss, item_token, '#'))
                        {
                            std::stringstream ss2(item_token);
                            std::string sub_tok;
                            while (std::getline(ss2, sub_tok, ','))
                            {
                                std::string norm_alt = normalize_name(sub_tok);
                                if (!norm_alt.empty() && primary_keys.count(norm_alt))
                                {
                                    target_key = primary_keys[norm_alt];
                                    break;
                                }
                            }
                            if (target_key != norm)
                            {
                                break;
                            }
                        }
                    }

                    int hd = -1, hip = -1;

                    // NASA provides explicit fields; EU relies on hostname/pl_name
                    if (litem.contains("hd_name") && litem["hd_name"].is_string())
                    {
                        hd = extract_cat_num(litem.value("hd_name", ""), "HD");
                    }
                    if (litem.contains("hip_name") && litem["hip_name"].is_string())
                    {
                        hip = extract_cat_num(litem.value("hip_name", ""), "HIP");
                    }

                    std::string hostname = litem.value("hostname", "");
                    if (hd == -1)
                    {
                        hd = std::max(extract_cat_num(hostname, "HD"), extract_cat_num(pl_name, "HD"));
                    }
                    if (hip == -1)
                    {
                        hip = std::max(extract_cat_num(hostname, "HIP"), extract_cat_num(pl_name, "HIP"));
                    }

                    if (litem.contains("alt_target_name") && litem["alt_target_name"].is_string())
                    {
                        std::string alt_str = litem.value("alt_target_name", "");
                        if (!alt_str.empty())
                        {
                            if (hd == -1)
                            {
                                hd = extract_cat_num(alt_str, "HD");
                            }
                            if (hip == -1)
                            {
                                hip = extract_cat_num(alt_str, "HIP");
                            }
                        }
                    }

                    std::string hd_alias = hd != -1 ? "hd" + std::to_string(hd) + letter : "";
                    std::string hip_alias = hip != -1 ? "hip" + std::to_string(hip) + letter : "";

                    // Point to existing canonical record if an alias matches
                    if (!hd_alias.empty() && primary_keys.count(hd_alias))
                    {
                        target_key = primary_keys[hd_alias];
                    }
                    else if (!hip_alias.empty() && primary_keys.count(hip_alias))
                    {
                        target_key = primary_keys[hip_alias];
                    }

                    // Register this planet's identifiers to the canonical target
                    primary_keys[norm] = target_key;
                    if (!hd_alias.empty())
                    {
                        primary_keys[hd_alias] = target_key;
                    }
                    if (!hip_alias.empty())
                    {
                        primary_keys[hip_alias] = target_key;
                    }

                    if (litem.contains("alt_target_name") && litem["alt_target_name"].is_string())
                    {
                        std::string alt_str = litem.value("alt_target_name", "");
                        std::stringstream ss(alt_str);
                        std::string item_token;
                        while (std::getline(ss, item_token, '#'))
                        {
                            std::stringstream ss2(item_token);
                            std::string sub_tok;
                            while (std::getline(ss2, sub_tok, ','))
                            {
                                std::string norm_alt = normalize_name(sub_tok);
                                if (!norm_alt.empty())
                                {
                                    primary_keys[norm_alt] = target_key;
                                }
                            }
                        }
                    }
                }

                // 2. Field-level Merge
                if (merged_planets.count(target_key))
                {
                    const json& previous = merged_planets.at(target_key);
                    const double first = previous.value("pl_orbper", json()).is_number() ? previous["pl_orbper"].get<double>() : 0;
                    const double second = litem.value("pl_orbper", json()).is_number() ? litem["pl_orbper"].get<double>() : 0;
                    if (first > 0 && second > 0 && fabs(first - second) > .05 * std::max(first, second))
                        target_key = norm + "@" + std::to_string(second);
                }
                if (merged_planets.find(target_key) != merged_planets.end())
                {
                    auto& existing = merged_planets[target_key];
                    merge_exoplanet_solution(existing, litem);
                    merge_exoplanet_metallicity(existing, litem);
                    for (auto& [key, value] : litem.items())
                    {
                        if (key.rfind("st_met", 0) == 0) continue;
                        if ((key == "pl_orbinclerr1" || key == "pl_orbinclerr2") &&
                            existing.contains("pl_orbincl") && !existing["pl_orbincl"].is_null() &&
                            existing["pl_orbincl"] != litem.value("pl_orbincl", json())) continue;
                        if (!value.is_null())
                        {
                            if (!existing.contains(key) || existing[key].is_null())
                            {
                                existing[key] = value;
                            }
                        }
                    }
                }
                else
                {
                    merged_planets[target_key] = litem;
                }
            };

            // Read EU First (ensures EU's naming convention remains the canonical root)
            try
            {
                if (!readBufferEU.empty())
                {
                    json eu_json = json::parse(readBufferEU);
                    normalize_uncertain_numbers(eu_json);

                    if (eu_json.is_array())
                    {
                        for (const auto& item : eu_json) register_planet(item, false);
                    }
                    else if (eu_json.contains("data") && eu_json.contains("columns"))
                    {
                        auto& columns = eu_json["columns"];
                        for (const auto& row_array : eu_json["data"])
                        {
                            json obj;
                            for (size_t i = 0; i < columns.size() && i < row_array.size(); ++i)
                            {
                                // Force the key to be a standard C++ string to prevent null-key crashes
                                std::string key = columns[i].value("name", "unknown_key");

                                // If the database returns null for a text field, replace it with an empty string.
                                // This protects register_planet() from std::string conversion crashes.
                                if (row_array[i].is_null() && columns[i].value("datatype", "") == "char")
                                {
                                    obj[key] = "";
                                }
                                else
                                {
                                    obj[key] = row_array[i];
                                }
                            }
                            register_planet(obj, false);
                        }
                    }
                }
            }
            catch (const json::exception&)
            {
                throw;
            }

            // The EU TAP table does not carry candidate rows. Its CSV catalog publishes them with dispositions.
            for (const auto& item : eu_candidates) register_planet(item, false);

            // Read NASA Second (fills in the gaps)
            try
            {
                if (!readBufferNASA.empty())
                {
                    json nasa_json = json::parse(readBufferNASA);
                    normalize_uncertain_numbers(nasa_json);

                    // NASA uses a flat JSON array of objects
                    if (nasa_json.is_array())
                    {
                        for (const auto& item : nasa_json)
                        {
                            register_planet(item, true);
                        }
                    }
                }
            }
            catch (const json::exception&)
            {
                throw;
            }

            // Repackage to array
            for (auto& [key, val] : merged_planets)
            {
                planets_array.push_back(val);
            }

            // Deduplicate across catalogs with spatial and orbital matching
            dedup_planets(planets_array);
            if (abort_load) return 0;

            const std::string temporary = std::string(exocache) + ".tmp";
            if (!planets_array.empty() && !abort_load)
            {
                std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
                write_catalog_json(output, planets_array, 4);
                output.close();
                if (output && !abort_load)
                {
                    replace_exoplanet_cache(temporary, exocache);
                }
                std::error_code error;
                fs::remove(temporary, error);
            }
        }
        catch (const json::exception&)
        {
            std::cerr << "Invalid TAP catalog data; trying the saved catalog." << std::endl;
            planets_array = json::array();
        }
    }
    if (planets_array.empty())
    {
        std::ifstream combined(exocache);
        if (combined) planets_array = catalog_records(json::parse(combined, nullptr, false));
        if (!planets_array.is_array() || planets_array.empty())
        {
            planets_array = std::move(eu_candidates);
            for (const char* path : {eu_cache, nasa_cache})
            {
                std::ifstream input(path);
                if (!input) continue;
                json provider = catalog_records(json::parse(input, nullptr, false));
                if (!valid_source(provider)) continue;
                for (auto& row : provider)
                    if (accept_exoplanet_source(row, path == nasa_cache)) planets_array.push_back(std::move(row));
            }
        }
        normalize_uncertain_numbers(planets_array);
        size_t prev_size = planets_array.size();
        planets_array.erase(std::remove_if(planets_array.begin(), planets_array.end(), [](json& row)
        {
            return !accept_exoplanet_source(row, row.value("source_catalog", "") == "NASA");
        }), planets_array.end());
        dedup_planets(planets_array);
        if (planets_array.size() < prev_size)
        {
            std::fstream out_fs(exocache, std::ios::out);
            if (out_fs)
            {
                write_catalog_json(out_fs, planets_array, 4);
                out_fs.close();
            }
        }
    }

    // The refereed TAP selection can lag the EU confirmation list. Prefer
    // the merged measurements whenever the planet already has an entry.
    if (!confirmed_rows.empty())
    {
        std::set<std::string> known;
        const auto remember = [&](const json& row)
        {
            for (const auto& key : exoplanet_alias_keys(row)) known.insert(key);
        };
        for (const auto& row : planets_array) remember(row);
        for (auto& row : confirmed_rows)
        {
            if (exoplanet_status_key(row.at("planet_status").get<std::string>()) != "confirmed") continue;
            const auto keys = exoplanet_alias_keys(row);
            if (std::any_of(keys.begin(), keys.end(), [&](const auto& key) { return known.count(key); })) continue;
            bool valid = false;
            exorow_from_json(row, &valid);
            if (!valid || !accept_exoplanet_source(row, false)) continue;
            remember(row);
            planets_array.push_back(std::move(row));
        }
    }

    add_rejection_links(planets_array);
    rejections.resolve();
    const auto before_status_filter = planets_array.size();
    planets_array.erase(std::remove_if(planets_array.begin(), planets_array.end(), [&](const json& row)
    {
        return rejections.excludes(row);
    }), planets_array.end());
    if (planets_array.size() != before_status_filter)
    {
        const std::string temporary = std::string(exocache) + ".tmp";
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        write_catalog_json(output, planets_array, 4);
        output.close();
        if (output && !abort_load) replace_exoplanet_cache(temporary, exocache);
        std::error_code error;
        fs::remove(temporary, error);
    }
    exoplanet_tap_catalog = planets_array;
    exoplanet_status_catalogs.erase(exocache);

    std::string tmp_cache = std::string(derived_cache) + ".tmp";
    FILE* cachefp = fopen(tmp_cache.c_str(), "wb");
    char cache_io_buf[65536];
    if (cachefp)
    {
        setvbuf(cachefp, cache_io_buf, _IOFBF, sizeof(cache_io_buf));
        fputs("# EXO_TRANSIT10\n", cachefp);
    }

    int rows_written = 0;
    Star* last_host_star = nullptr;
    std::string last_hostname;
    std::vector<ExoRow> deferred_hosts;
    std::map<std::string, bool> catalog_hosts;

    for (const auto& jrow : planets_array)
    {
        alienorum::CatalogLock catalog_lock(catalog_mutex);
        if (abort_load)
        {
            break;
        }

        if (ncelobjs >= MAX_CELOBJS)
        {
            std::cerr << "Warning: Maximum sequential object allocation threshold reached (" << MAX_CELOBJS << ")." << std::endl;
            break;
        }

        bool ok = false;
        ExoRow row = exorow_from_json(jrow, &ok);
        if (!ok)
        {
            continue;
        }


        catalog_hosts[row.hostname] = true;
        if (!exorow_has_position(row) && host_positions.count(row.hostname))
        {
            if (stars_only)
            {
                deferred_hosts.push_back(row);
                continue;
            }
            apply_exoplanet_host_position(row, host_positions);
        }

        Star* host_star = nullptr;
        bool was_new = false;

        // Check consecutive-row cache first (planets are grouped by hostname)
        if (!row.hostname.empty() && row.hostname == last_hostname && last_host_star)
        {
            host_star = last_host_star;
        }
        else
        {
            host_star = resolve_or_create_exostar(row, loaded_starsonly, &was_new, &host_lookup);
            last_host_star = host_star;
            last_hostname = row.hostname;
        }

        if (!host_star)
        {
            continue;
        }
        apply_exoplanet_metallicity(row, host_star);

        if (stars_only)
        {
            if (was_new && cachefp)
            {
                exorow_write_line(cachefp, row);
                rows_written++;
            }
            continue;
        }

        if (add_exoplanet_from_row(row, host_star, planet_celids, result, &host_lookup))
        {
            if (cachefp)
            {
                exorow_write_line(cachefp, row);
                rows_written++;
            }
        }

        if (!(result & 0x7f))
        {
            lmss.str("");
            lmss << "Loaded " << result << " exoplanets from TAP catalogs...";
            mtx.lock();
            loading_msg = lmss.str();
            mtx.unlock();
        }
    }

    // A host can remain valid after its reported planet was rejected.
    if (stars_only)
    {
        for (const auto& entry : host_positions)
        {
            if (!catalog_hosts.count(entry.first))
            {
                deferred_hosts.push_back(entry.second);
            }
        }
    }

    // Recover identified hosts after the ordinary star pass, before committing its cache.
    for (ExoRow& row : deferred_hosts)
    {
        alienorum::CatalogLock catalog_lock(catalog_mutex);
        if (abort_load || ncelobjs >= MAX_CELOBJS)
        {
            break;
        }
        apply_exoplanet_host_position(row, host_positions);
        bool was_new = false;
        Star* host_star = resolve_or_create_exostar(row, loaded_starsonly, &was_new, &host_lookup);
        apply_exoplanet_metallicity(row, host_star);
        if (host_star && was_new && cachefp)
        {
            exorow_write_line(cachefp, row);
            rows_written++;
        }
    }

    if (cachefp)
    {
        const bool failed = ferror(cachefp);
        const int closed = fclose(cachefp);
        if (!failed && closed == 0 && !abort_load && rows_written > 0)
        {
            if (!replace_exoplanet_cache(tmp_cache, derived_cache)) std::remove(tmp_cache.c_str());
        }
        else
        {
            std::remove(tmp_cache.c_str());
        }
    }
    apply_exoplanet_names(planet_celids, &host_lookup);
    if (stars_only) loaded_starsonly = true;

    return result;
}

// ---- Galaxies --------------------------------------------------------------------------------
//
// UNGC (Karachentsev+ 2013, J/AJ/145/101) first: 869 Local Volume galaxies with MEASURED distances
// (TRGB, Cepheids), which inside ~20 Mpc is the only kind worth having -- peculiar motion swamps
// the Hubble flow there, and Andromeda's velocity is outright negative. RC3 (de Vaucouleurs+ 1991,
// VII/155) then supplies the other 23000 by velocity, plus the position angles the UNGC lacks.
// Deduplication is positional (within an arcminute), the two catalogs' spellings being hopeless.

// A galaxy's position goes into location.galactic_center, in MILLIONS OF LIGHT YEARS rather than
// the metres everything else uses (see CelestialLocation) -- a coarse unit at the top of the
// hierarchy is what stops a 3e24 m distance leaking down into every star's system_center.
static void place_galaxy(Galaxy *g, double ra, double decl, double distance_mpc)
{
    const double mly_per_mpc = 3.26156;                     // 1 parsec = 3.26156 light years
    g->right_ascension = ra;
    g->declination = decl;
    g->epoch = J2000;
    g->distance = distance_mpc * 1e6 * parsec;              // convert to meters
    g->distance_known = true;
    g->volumetric_mean_radius = g->distance * g->angular_diameter * 0.5;
    g->location.galactic_center = Point::from_ra_dec(ra, decl, distance_mpc * mly_per_mpc);
    g->location.system_center = Point(0, 0, 0);
    g->location.local_position = Point(0, 0, 0);
}

// Bring the UNGC's "NGC0224" into line with the RC3's "NGC 224" -- letters followed straight away
// by digits get a space, and the zero padding goes -- so one search finds Andromeda from either
// catalog. Names of any other shape ("HolmIX", "[KK2000] 57") are left exactly as they are.
static std::string normalize_galaxy_name(const std::string &raw)
{
    // The UNGC spells the Messier objects out in full and zero-padded ("MESSIER031"). Nobody
    // writes them that way or searches for them that way, so these become "M31".
    if (raw.size() > 7 && !raw.compare(0, 7, "MESSIER"))
    {
        size_t d = 7;
        while (d < raw.size() && raw[d] == '0') d++;
        if (d < raw.size()) return std::string("M") + raw.substr(d);
    }

    size_t letters = 0;
    while (letters < raw.size() && isalpha((unsigned char)raw[letters])) letters++;
    if (!letters || letters >= raw.size()) return raw;
    if (!isdigit((unsigned char)raw[letters])) return raw;

    size_t digits = letters;
    while (digits < raw.size() && raw[digits] == '0') digits++;         // drop the padding
    if (digits >= raw.size() || !isdigit((unsigned char)raw[digits])) digits = letters;

    return raw.substr(0, letters) + " " + raw.substr(digits);
}

// Deprojected inclination, by the Hubble relation as refined by Holmberg:
//     cos^2(i) = ((b/a)^2 - q0^2) / (1 - q0^2)
// q0 is a disc's thickness -- the axis ratio it still shows seen exactly edge-on. The values below
// are fitted against the UNGC's own inclination column, which keeps the RC3 galaxies on the same
// convention.
// For spheroids and ellipticals (T < 0 or dwarf morphology "Sph"), the flattening is
// intrinsic 3D shape rather than a tilted thin disc. They take 90 degrees (half_pi) so their
// polar symmetry axis lies in the plane of the sky as seen from Earth, reproducing the cataloged
// axis ratio and position angle when projected as a 3D spheroid.
static double galaxy_inclination(double axis_ratio, double T, bool T_known, const char* morph_type = nullptr)
{
    if ((T_known && T < 0) || (morph_type && (strstr(morph_type, "Sph") || strstr(morph_type, "sph"))))
    {
        return half_pi;
    }

    double q0 = 0.20;                                   // the classic value, for an unknown type
    if (T_known)
    {
        if (T <= 4.0)
        {
            q0 = 0.26;                        // early spirals, thicker discs
        }
        else if (T <= 7.0)
        {
            q0 = 0.16;                   // late spirals, the thinnest
        }
        else
        {
            q0 = 0.42;                                 // irregulars, genuinely puffy
        }
    }

    if (axis_ratio >= 1.0)
    {
        return 0;                    // round on the sky: face-on
    }
    if (axis_ratio <= q0)
    {
        return half_pi;               // at or past the edge-on limit
    }

    double cos2 = (axis_ratio*axis_ratio - q0*q0) / (1.0 - q0*q0);
    if (cos2 < 0)
    {
        cos2 = 0;
    }
    if (cos2 > 1)
    {
        cos2 = 1;
    }
    return acos(sqrt(cos2));
}

static double galaxy_apparent_to_absolute(double apparent, double distance_m)
{
    if (!(distance_m > 0)) return 0;
    double parsecs = distance_m / parsec;
    if (parsecs < 1) return 0;
    return apparent - 5.0 * (log10(parsecs) - 1.0);
}

static void read_rc3_magnitude(const char* record, Galaxy& galaxy)
{
    char field[16];
    double magnitude = 0;
    CatalogReader::read_field_onebased(record, 190, 194, field);
    const bool total_magnitude = parse_numeric_value(field, magnitude);
    if (!total_magnitude)
    {
        // RC3 also provides a photographic magnitude calibrated to the total B scale.
        CatalogReader::read_field_onebased(record, 201, 205, field);
        if (!parse_numeric_value(field, magnitude)) return;
    }
    galaxy.apparent_magnitude = magnitude;
    galaxy.apparent_magnitude_supplied = true;
    galaxy.apparent_magnitude_estimated = !total_magnitude;
    galaxy.absolute_magnitude = galaxy_apparent_to_absolute(magnitude, galaxy.distance);
}

int CatalogReader::read_UNGC_catalog(CelestialObject **cels, int max)
{
    std::string path = "catalogs" _FILESLASH "UNGC" _FILESLASH "table1.dat";
    char buffer[1024], field[64];
    int num_read = 0, offset;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    // Keyed on the RAW catalog name, so table2 below -- which spells them the same way -- matches
    // straight off, before normalize_galaxy_name() rewrites them for the user's benefit.
    std::map<std::string, Galaxy*> by_raw_name;

    while (fgets(buffer, sizeof(buffer)-2, fp))
    {
        if (ncelobjs >= max-1) break;
        if (strlen(buffer) < 120) continue;

        //  115-119  F5.2  Mpc  Dist   Distance to galaxy
        read_field_onebased(buffer, 115, 119, field);
        double dist_mpc = atof(field);
        if (!(dist_mpc > 0)) continue;              // without a distance there is nowhere to put it

        Galaxy *g = new Galaxy();

        //   1- 18  A18  Name
        read_field_onebased(buffer, 1, 18, field);
        std::string raw_name = trim(field);
        snprintf(g->name, sizeof(g->name), "%s", normalize_galaxy_name(raw_name).c_str());
        if (!strlen(g->name))
        {
            delete g;
            continue;
        }

        //  20-29 RA (h m s), 31-39 Dec (sign d m s), both J2000
        read_field_onebased(buffer, 20, 21, field);
        double deg = atof(field) * 15;
        read_field_onebased(buffer, 23, 24, field);
        double mnt = atof(field) * 15;
        read_field_onebased(buffer, 26, 29, field);
        double sec = atof(field) * 15;
        g->right_ascension = (deg + mnt/60 + sec/3600) * fiftyseventh;

        read_field_onebased(buffer, 31, 31, field);
        int sgn = (field[0] == '-') ? -1 : 1;
        read_field_onebased(buffer, 32, 33, field);
        deg = atof(field);
        read_field_onebased(buffer, 35, 36, field);
        mnt = atof(field);
        read_field_onebased(buffer, 38, 39, field);
        sec = atof(field);
        g->declination = (deg + mnt/60 + sec/3600) * fiftyseventh * sgn;

        place_galaxy(g, g->right_ascension, g->declination, dist_mpc);

        //  41-46 a26 (arcmin), 48-51 b/a
        read_field_onebased(buffer, 41, 46, field);
        g->angular_diameter = atof(field) * fiftyseventh / 60.0;
        read_field_onebased(buffer, 48, 51, field);
        double ba = atof(field);
        if (ba > 0 && ba <= 1) g->axis_ratio = ba;

        //  66-70 Bmag
        read_field_onebased(buffer, 66, 70, field);
        double bt = 0;
        if (parse_numeric_value(field, bt))
        {
            g->apparent_magnitude = bt;
            g->apparent_magnitude_supplied = true;
            g->absolute_magnitude = galaxy_apparent_to_absolute(bt, g->distance);
        }

        //  99-100 T-type, 102-106 dwarf morphology
        read_field_onebased(buffer, 99, 100, field);
        if (strlen(trim(field).c_str()))
        {
            g->morphological_T = atof(field);
            g->T_known = true;
        }
        read_field_onebased(buffer, 102, 106, field);
        snprintf(g->morph_type, sizeof(g->morph_type), "%s", trim(field).c_str());

        // 110-113 heliocentric radial velocity, km/s
        read_field_onebased(buffer, 110, 113, field);
        g->radial_velocity = atof(field) * 1000.0;

        // Deprojected for now; table2 below replaces it wherever the catalog has its own.
        g->inclination = galaxy_inclination(g->axis_ratio, g->morphological_T, g->T_known, g->morph_type);

        g->apply_catalog_properties();
        g->location.equatorial_plane = g->location.local_system_plane
                                       = system_plane_from_incl_and_node(g->inclination, g->position_angle, (Point)g->location);

        g->cenobj = g;
        g->distance_known = true;
        g->known_poles = g->position_angle_known;
        g->volumetric_mean_radius = g->distance * g->angular_diameter * 0.5;
        g->BV_color = -bv_correction;
        g->is_bv_observed = true;
        by_raw_name[raw_name] = g;
        append_cel(g);
        num_read++;
    }

    fclose(fp);

    // table2 carries the catalog's own inclination (bytes 47-48, degrees from face-on). Preferred
    // over the deprojection: where they disagree it is a kinematic inclination from the HI line
    // width, which owes nothing to the photometry.
    path = "catalogs" _FILESLASH "UNGC" _FILESLASH "table2.dat";
    fp = fopen(path.c_str(), "rb");
    if (fp)
    {
        while (fgets(buffer, sizeof(buffer)-2, fp))
        {
            if (strlen(buffer) < 48) continue;
            read_field_onebased(buffer, 1, 18, field);
            std::map<std::string, Galaxy*>::iterator it = by_raw_name.find(trim(field));
            if (it == by_raw_name.end()) continue;

            read_field_onebased(buffer, 47, 48, field);
            if (!strlen(trim(field).c_str()))
            {
                continue;
            }
            Galaxy *ig = it->second;
            ig->inclination = atof(field) * fiftyseventh;
            ig->apply_catalog_properties();
            ig->location.equatorial_plane =
                ig->location.local_system_plane =
                    system_plane_from_incl_and_node(ig->inclination, ig->position_angle, (Point)ig->location);
        }
        fclose(fp);
    }

    return num_read;
}

int CatalogReader::read_RC3_catalog(CelestialObject **cels, int max)
{
    std::string path = "catalogs" _FILESLASH "RC3" _FILESLASH "rc3";
    char buffer[1024], field[64];
    int num_read = 0, offset, i;

    for (ncelobjs=0; cels[ncelobjs]; ncelobjs++);
    for (offset=0; offset<max && cels[offset]; offset++);
    if (offset >= (max-1)) return 0;

    FILE* fp = fopen(path.c_str(), "rb");

    if (!fp)
    {
        std::string gzpath = path + ".gz";
        if (file_exists(gzpath.c_str()))
        {
            extract_archive(gzpath.c_str());
            fp = fopen(path.c_str(), "rb");
        }
    }

    if (!fp) return 0;

    // Galaxies already loaded (i.e. by the UNGC), for the duplicate test below.
    std::vector<Galaxy*> known;
    for (i=0; cels[i] && i<max; i++)
    {
        if (cels[i]->typeclass() != class_galaxy) continue;
        known.push_back((Galaxy*)cels[i]);
    }
    const double dup_limit = fiftyseventh / 60.0;           // one arcminute

    // The RC3 quotes velocity, not distance. Everything closer than this is the Local Volume,
    // where that conversion is meaningless -- and is exactly what the UNGC already covered.
    const double min_velocity = 250.0;                      // km/s, about 3.5 Mpc

    while (fgets(buffer, sizeof(buffer)-2, fp))
    {
        if (abort_load) { fclose(fp); return num_read; }
        if (ncelobjs >= max-1) break;
        if (strlen(buffer) < 340) continue;

        //   1-  8 RA (h m s), 10-16 Dec (sign d m s), J2000
        read_field_onebased(buffer, 1, 2, field);
        double deg = atof(field) * 15;
        read_field_onebased(buffer, 3, 4, field);
        double mnt = atof(field) * 15;
        read_field_onebased(buffer, 5, 8, field);
        double sec = atof(field) * 15;
        double ra = (deg + mnt/60 + sec/3600) * fiftyseventh;

        read_field_onebased(buffer, 10, 10, field);
        int sgn = (field[0] == '-') ? -1 : 1;
        read_field_onebased(buffer, 11, 12, field);
        deg = atof(field);
        read_field_onebased(buffer, 13, 14, field);
        mnt = atof(field);
        read_field_onebased(buffer, 15, 16, field);
        sec = atof(field);
        double decl = (deg + mnt/60 + sec/3600) * fiftyseventh * sgn;

        Galaxy *dup = nullptr;
        for (size_t k = 0; k < known.size(); k++)
        {
            if (fabs(known[k]->declination - decl) > dup_limit) continue;    // cheap reject first
            if (fabs(known[k]->right_ascension - ra) * cos(decl) > dup_limit) continue;
            dup = known[k];
            break;
        }

        if (dup)
        {
            dup->inclination = dup->inclination
                               ? dup->inclination
                               : galaxy_inclination(dup->axis_ratio, dup->morphological_T, dup->T_known, dup->morph_type);

            // The UNGC entry stands, its measured distance being the better number -- but it has
            // no position angle and often no morphology, both of which the RC3 carries and an
            // oriented ellipse wants. Fill the gaps rather than discard the record.
            if (!dup->position_angle_known)
            {
                read_field_onebased(buffer, 186, 188, field);
                if (strlen(trim(field).c_str()))
                {
                    dup->position_angle = atof(field) * fiftyseventh;
                    dup->position_angle_known = true;
                }
            }
            dup->apply_catalog_properties();
            if (!dup->has_apparent_magnitude()) read_rc3_magnitude(buffer, *dup);
            dup->known_poles = dup->position_angle_known;
            dup->location.equatorial_plane = dup->location.local_system_plane =
                                                 system_plane_from_incl_and_node(dup->inclination, dup->position_angle, (Point)dup->location);
            if (!strlen(dup->morph_type))
            {
                read_field_onebased(buffer, 118, 124, field);
                snprintf(dup->morph_type, sizeof(dup->morph_type), "%s", trim(field).c_str());
            }
            if (!dup->T_known)
            {
                read_field_onebased(buffer, 132, 135, field);
                if (strlen(trim(field).c_str()))
                {
                    dup->morphological_T = atof(field);
                    dup->T_known = true;
                }
            }
            continue;
        }

        // Velocity is tested only here, after the duplicates above have handed over their position
        // angles -- the nearby galaxies the UNGC placed are slow, some outright approaching.
        // Preference order: 359-363 V3K (referred to the CMB, so our own motion is already out,
        // which is what the Hubble law wants, and much the best populated), then 343-347 cz
        // (optical heliocentric), then 334-338 V21 (HI).
        read_field_onebased(buffer, 359, 363, field);
        double v21 = atof(field);
        if (!v21)
        {
            read_field_onebased(buffer, 343, 347, field);
            v21 = atof(field);
        }
        if (!v21)
        {
            read_field_onebased(buffer, 334, 338, field);
            v21 = atof(field);
        }
        if (v21 < min_velocity) continue;

        Galaxy *g = new Galaxy();
        g->radial_velocity = v21 * 1000.0;
        place_galaxy(g, ra, decl, Galaxy::hubble_distance_mpc(g->radial_velocity));
        g->distance_estimated = true;

        //  63- 74 name, 75- 89 alternate name. Either may be blank; prefer the first.
        read_field_onebased(buffer, 63, 74, field);
        std::string nm = trim(field);
        if (!nm.size())
        {
            read_field_onebased(buffer, 75, 89, field);
            nm = trim(field);
        }
        if (!nm.size())
        {
            read_field_onebased(buffer, 106, 116, field);
            nm = trim(field);
        }
        if (!nm.size())
        {
            delete g;
            continue;
        }
        // The RC3 pads its catalog numbers out ("NGC   224"); squeeze the run of spaces so the
        // name reads the way anyone would write it.
        std::string squeezed;
        for (size_t k = 0; k < nm.size(); k++)
        {
            if (nm[k] == ' ' && squeezed.size() && squeezed[squeezed.size()-1] == ' ') continue;
            squeezed += nm[k];
        }
        snprintf(g->name, sizeof(g->name), "%s", squeezed.c_str());

        // 106-116 PGC number, printed as "PGC 2557"
        read_field_onebased(buffer, 106, 116, field);
        {
            const char *digits = field;
            while (*digits && (*digits < '0' || *digits > '9')) digits++;
            g->PGC = (uint32_t)atoi(digits);
        }

        // 118-124 type as printed, 132-135 Hubble stage T
        read_field_onebased(buffer, 118, 124, field);
        snprintf(g->morph_type, sizeof(g->morph_type), "%s", trim(field).c_str());
        read_field_onebased(buffer, 132, 135, field);
        if (strlen(trim(field).c_str()))
        {
            g->morphological_T = atof(field);
            g->T_known = true;
        }

        // 152-155 log D25 and 162-165 log R25, both logarithms: D25 in units of 0.1 arcmin (so
        // that the entries stay positive), R25 the major/minor ratio. axis_ratio is its reciprocal.
        read_field_onebased(buffer, 152, 155, field);
        if (strlen(trim(field).c_str()))
            g->angular_diameter = pow(10.0, atof(field)) * 0.1 * fiftyseventh / 60.0;
        read_field_onebased(buffer, 162, 165, field);
        if (strlen(trim(field).c_str()))
        {
            double r25 = pow(10.0, atof(field));
            if (r25 >= 1.0) g->axis_ratio = 1.0 / r25;
        }

        g->inclination = galaxy_inclination(g->axis_ratio, g->morphological_T, g->T_known, g->morph_type);

        // 186-188 position angle of the major axis, degrees
        read_field_onebased(buffer, 186, 188, field);
        if (strlen(trim(field).c_str()))
        {
            g->position_angle = atof(field) * fiftyseventh;
            g->position_angle_known = true;
        }
        g->apply_catalog_properties();
        g->known_poles = g->position_angle_known;
        g->location.equatorial_plane = g->location.local_system_plane
                                       = system_plane_from_incl_and_node(g->inclination, g->position_angle, (Point)g->location);

        read_rc3_magnitude(buffer, *g);

        g->cenobj = g;
        g->distance_known = true;       // treat it as known anyway, so that the distance appears in the N panel.
        g->volumetric_mean_radius = g->distance * g->angular_diameter * 0.5;
        g->BV_color = -bv_correction;
        g->is_bv_observed = true;
        append_cel(g);
        num_read++;
    }

    fclose(fp);
    return num_read;
}
