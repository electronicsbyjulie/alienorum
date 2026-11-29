
#include <math.h>
#include <atomic>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <memory>
#include <limits>
#include <optional>
#include <charconv>
#include "celestial.h"
#include "displayunits.h"
#include "objectsearch.h"
#include "surfaceoptions.h"
#include "texturegeneration.h"
#include "shore.h"
#include "cloudclimate.h"
#include "surfacephase.h"
#include "giantclouds.h"
#include "giantreflectance.h"
#include "lavafissures.h"
#include "terrain_contours.h"
#include "volcanicterrain.h"
#include "craterprofile.h"
#include "wdcolor.h"
#include "browncolor.h"
#include "mdwarfcolor.h"
#include "sunspots.h"
#include "../loaders.h"

using namespace alienorum;

namespace
{
    constexpr std::array<unsigned char, 3> procedural_sea_ice_color = {224, 240, 252};
}

CelestialObject **cels, *mycenobj = nullptr;
std::vector<std::vector<CelestialObject*>> first_letter_index;
std::map<std::string,std::vector<CelestialObject*>> constellation_index;

std::vector<CelestialObject*> lsyscache;

bool *celskip, *discinstead;
double *vmag_cache, *bloomrad_cache, *angular_radius;
CelestialLocation here;
double azimuth_correction = 0, bigcel_sz = 0;
typedef struct my_jpeg_error_mgr * my_error_ptr;
Locale *is_a_locale_under_cursor = nullptr, *selected_locale = nullptr;
CelestialObject *biggest_cel = nullptr;

int alienorum::CelestialObject::cel_rand()
{
    std::uniform_int_distribution<int> dist;
    return dist(rng);
}

double alienorum::CelestialObject::cel_frand(double min, double max)
{
    std::uniform_real_distribution<double> dist(min, max);
    return dist(rng);
}

double alienorum::CelestialObject::stellar_day()
{
    const double rotation = std::abs(sidereal_rotational_period);
    if (!(rotation > 0)) return 0;

    CelestialObject* light = get_light_center();
    const CelestialObject* illuminated = this;
    while (light && illuminated->orbit && illuminated->orbit->center && illuminated->orbit->center != light)
        illuminated = illuminated->orbit->center;

    const double year = light && illuminated->orbit && illuminated->orbit->center == light
        ? illuminated->orbit->period : 0;
    if (!(year > 0)) return rotation;

    const bool retrograde = sidereal_rotational_period < 0 || std::cos(obliquity) < 0;
    const double relative_rate = (retrograde ? -1.0 : 1.0) / rotation - 1.0 / year;
    return relative_rate == 0 ? INFINITY : std::abs(1.0 / relative_rate);
}

CelestialObject::CelestialObject()
{
    memset(name, 0, 32*sizeof(char));
}

CelestialObject::~CelestialObject()
{
    retire_object_search_target(this);
    if (alert_rise || alert_set) invalidate_horizon_alerts();
    if (cels && seqno >= 0 && seqno < ncelobjs && cels[seqno] == this) invalidate_frame_objects();
    if (merged_day_map)
    {
        delete merged_day_map;
        merged_day_map = nullptr;
    }
    if (merged_night_map)
    {
        delete merged_night_map;
        merged_night_map = nullptr;
    }

    Map *maps[5] = { surf_map, cloud_map, night_map, ring_map, ringx_map };
    for (int m = 0; m < 5; m++)
    {
        if (!maps[m])
        {
            continue;
        }
        for (int n = m + 1; n < 5; n++)
        {
            if (maps[n] == maps[m])
            {
                maps[n] = nullptr;
            }
        }
        delete maps[m];
    }
    surf_map = nullptr;
    cloud_map = nullptr;
    night_map = nullptr;
    ring_map = nullptr;
    ringx_map = nullptr;
}

bool CelestialObject::clouds_are_transparent() const
{
    if (transparent_clouds) return true;
    if (overcast || !surf_map || !uses_rocky_map(type) || !cloud_map || !cloud_map->procedurally_generated) return false;

    // Fictional systems can save a world before its first cloud texture exists.
    const auto* host = const_cast<CelestialObject*>(this)->get_light_center();
    return host && host->typeclass() == class_star && static_cast<const Star*>(host)->fictional_origin.is_object()
        && cloud_map->cloud_texture_has_gaps();
}

Map* CelestialObject::get_day_map()
{
    const bool transparent = clouds_are_transparent();
    if (show_clouds && transparent && surf_map)
    {
        if (cloud_map && cloud_map->is_complete())
        {
            if (!merged_day_map || merged_day_cloud_gen != cloud_map->gen || merged_day_surf_gen != surf_map->gen)
            {
                if (!merged_day_map)
                {
                    merged_day_map = new Map(this);
                }
                if (!merged_day_map->create_merged_day(surf_map, cloud_map))
                {
                    return surf_map;
                }
                merged_day_cloud_gen = cloud_map->gen;
                merged_day_surf_gen = surf_map->gen;
            }
            else if (merged_day_map->water_phase_revision() != surf_map->water_phase_revision())
                merged_day_map->create_merged_day(surf_map, cloud_map);
            return merged_day_map;
        }
        else
        {
            return surf_map;
        }
    }

    if (!show_clouds)
    {
        return surf_map ? surf_map : cloud_map;
    }

    if (transparent && surf_map && (!cloud_map || !cloud_map->is_complete()))
    {
        return surf_map;
    }

    return cloud_map ? cloud_map : surf_map;
}

void CelestialObject::update_texture_color()
{
    if (typeclass() != class_planet && typeclass() != class_moon) return;

    Planet* body = static_cast<Planet*>(this);
    body->generated_texture_bv = NAN;

    // DO NOT override observational B-V colors of known objects with observed texture map averages!
    if ((surf_map && !surf_map->procedurally_generated)
        || (cloud_map && !cloud_map->procedurally_generated)) return;
    if (is_bv_observed) return;

    Map* map = cloud_map && cloud_map->is_complete() ? cloud_map : surf_map;
    Map composite(this);
    if (clouds_are_transparent() && surf_map && surf_map->is_complete() && cloud_map && cloud_map->is_complete()
        && composite.create_merged_day(surf_map, cloud_map)) map = &composite;
    if (!map || !map->is_complete()) return;
    const double measured = map->texture_bv(this);
    if (!std::isfinite(measured)) return;
    const double generated_bv = measured;
    body->generated_texture_color = map->mean_texture_color(this);
    body->generated_texture_bv = generated_bv;
    const Color mean_color = body->generated_texture_color;
    if (mean_color.red > 0 && mean_color.green > 0)
        VR_color = log(mean_color.red / mean_color.green) * invlogmagnbase - bv_correction;
    // A previous texture may carry a different B-V zero point. Validate its
    // physical provenance independently of the color being replaced.
    const auto& model = body->giant_color_model;
    const auto& prior_color = model.contains("texture") ? model["texture"] : model;
    const bool spectral = (type == gas_giant || type == ice_giant) && prior_color.is_object()
        && prior_color.contains("BV") && prior_color["BV"].is_number()
        && valid_giant_reflectance(model, prior_color["BV"].get<double>());
    if (spectral)
    {
        Color mean = map->mean_texture_color(this);
        const double vr = VR_color;
        mean.normalize(1);
        body->giant_color_model["texture"] =
        {
            {"BV", generated_bv}, {"VR", vr}, {"rgb", {mean.red, mean.green, mean.blue}}
        };
        body->VR_color = vr;
        body->lock_bv_color = false;
    }
    BV_color = generated_bv;
}

Map* CelestialObject::surface_night_map() const
{
    return night_map ? night_map : surf_map ? surf_map->emission_map() : nullptr;
}

Map* CelestialObject::get_night_map()
{
    if (night_map && surf_map) night_map->update_night_phase(surf_map);
    Map* source = surface_night_map();
    if (show_clouds && clouds_are_transparent() && cloud_map && cloud_map->is_complete() && (source || uses_rocky_map(type)))
    {
        if (!merged_night_map || merged_night_cloud_gen != cloud_map->gen || merged_night_map_gen != (source ? source->gen : 0))
        {
            if (!merged_night_map)
            {
                merged_night_map = new Map(this);
            }
            if (!merged_night_map->create_merged_night(source, cloud_map))
            {
                return source;
            }
            merged_night_cloud_gen = cloud_map->gen;
            merged_night_map_gen = source ? source->gen : 0;
        }
        else if (source && merged_night_map->water_phase_revision() != source->water_phase_revision())
            merged_night_map->create_merged_night(source, cloud_map);
        return merged_night_map;
    }
    return source;
}

double alienorum::CelestialObject::get_horizon_angle()
{
    double d = tmprel.magnitude();
    return acos(std::clamp(get_equatorial_radius() / fmax(d, 1e-29), 0.0, 1.0));
}

double alienorum::CelestialObject::get_horizon_distance()
{
    return tmprel.magnitude() - volumetric_mean_radius * cos(get_horizon_angle());
}

struct alienorum::BodyRotationModel
{
    json source;
    // Pole coefficients are in degrees per Julian century and W is in degrees per day.
    std::array<double, 3> pole_ra, pole_dec, meridian, texture_meridian{};
    // Each row holds three phase coefficients, then amplitudes for RA, declination and W.
    std::vector<std::array<double, 6>> terms;
    // Julian dates paired with continuous west longitude in the texture's rotation system.
    std::vector<std::array<double, 2>> drift;
    bool civil_time = false;
    double legacy_longitude_offset = 0;
    double feature_longitude = 0, future_drift = 0, nominal_light_time = 0;
    double observed_at = NAN, light_time = 0;
    double evaluated_at = NAN, evaluated_light_time = 0, texture_phase = 0;
    Rotation reference_plane, equatorial_plane;
    Point prime_meridian;
};

namespace
{
    double utc_to_tt_seconds(double jd)
    {
        // Effective dates from the NAIF leap-seconds kernel. Before 1972 this uses 10 s for TAI-UTC.
        constexpr double leap_dates[] = {2441499.5, 2441683.5, 2442048.5, 2442413.5, 2442778.5,
            2443144.5, 2443509.5, 2443874.5, 2444239.5, 2444786.5, 2445151.5, 2445516.5,
            2446247.5, 2447161.5, 2447892.5, 2448257.5, 2448804.5, 2449169.5, 2449534.5,
            2450083.5, 2450630.5, 2451179.5, 2453736.5, 2454832.5, 2456109.5, 2457204.5, 2457754.5};
        return 42.184 + (std::upper_bound(std::begin(leap_dates), std::end(leap_dates), jd) - std::begin(leap_dates));
    }

    double rotation_polynomial(const std::array<double, 3>& coefficients, double time)
    {
        return coefficients[0] + time * (coefficients[1] + time * coefficients[2]);
    }

    double feature_drift(const BodyRotationModel& model, double jd)
    {
        const auto& points = model.drift;
        auto after = std::upper_bound(points.begin(), points.end(), jd,
            [](double date, const auto& point) { return date < point[0]; });
        if (after == points.begin()) return points.front()[1];
        const auto& before = *(after - 1);
        if (after == points.end()) return before[1] + (jd - before[0]) * model.future_drift;
        return before[1] + (jd - before[0]) * ((*after)[1] - before[1]) / ((*after)[0] - before[0]);
    }
}

bool CelestialObject::set_rotation_model(const json& record)
{
    if (manual_rotation) return false;
    auto model = std::make_shared<BodyRotationModel>();
    const auto finite = [](const auto& values)
    {
        return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); });
    };
    try
    {
        record.at("pole_ra").get_to(model->pole_ra);
        record.at("pole_dec").get_to(model->pole_dec);
        record.at("meridian").get_to(model->meridian);
        model->civil_time = record.value("civil_time", false);
        model->legacy_longitude_offset = record.value("legacy_longitude_offset", 0.0) * fiftyseventh;
        if (auto terms = record.find("terms"); terms != record.end()) terms->get_to(model->terms);
        if (auto texture = record.find("texture"); texture != record.end())
        {
            texture->at("meridian").get_to(model->texture_meridian);
            texture->at("drift").get_to(model->drift);
            model->feature_longitude = texture->at("feature_longitude").get<double>();
            model->future_drift = texture->value("future_drift", 0.0);
            model->nominal_light_time = texture->value("nominal_light_time", 0.0);
            const auto unordered_date = [](const auto& a, const auto& b) { return a[0] >= b[0]; };
            if (model->drift.empty() || !finite(model->texture_meridian)
                || !std::all_of(model->drift.begin(), model->drift.end(), finite)
                || std::adjacent_find(model->drift.begin(), model->drift.end(), unordered_date) != model->drift.end()
                || !std::isfinite(model->feature_longitude) || !std::isfinite(model->future_drift)
                || !std::isfinite(model->nominal_light_time) || model->nominal_light_time < 0) return false;
        }
    }
    catch (const json::exception&)
    {
        return false;
    }
    if (!finite(model->pole_ra) || !finite(model->pole_dec) || !finite(model->meridian)
        || !std::isfinite(model->legacy_longitude_offset)
        || !std::all_of(model->terms.begin(), model->terms.end(), finite)) return false;
    model->source = record;
    rotation_model = std::move(model);
    lock_equatorial_plane = known_poles = true;
    update_rotation_model();
    return true;
}

void CelestialObject::use_manual_rotation()
{
    if (rotation_model)
    {
        rotation_model.reset();
        manual_rotation = true;
    }
}

void CelestialObject::set_texture_light_time(double seconds)
{
    if (rotation_model && !rotation_model->drift.empty() && std::isfinite(seconds) && seconds >= 0)
    {
        rotation_model->observed_at = simnow;
        rotation_model->light_time = seconds;
    }
}

void CelestialObject::update_rotation_model()
{
    if (!rotation_model) return;
    auto& model = *rotation_model;
    const auto& plane = location.local_system_plane;
    const double delay = model.observed_at == simnow ? model.light_time : model.nominal_light_time;
    if (model.evaluated_at != simnow || model.evaluated_light_time != delay
        || model.reference_plane.a != plane.a || !(model.reference_plane.v == plane.v))
    {
        // The simulation clock starts at midnight UTC. IAU polynomials start at noon TDB.
        // TT approximates TDB to milliseconds for evaluating these polynomials.
        const double elapsed = (simnow - J2000_TIME_T) / oneday;
        const double tt = model.civil_time ? 0.0 : utc_to_tt_seconds(J2000 + elapsed) / oneday;
        constexpr double orientation_epoch = 2451545.0;
        const double days = (J2000 - orientation_epoch) + elapsed + tt;
        const double centuries = days / 36525;
        double ra = rotation_polynomial(model.pole_ra, centuries);
        double dec = rotation_polynomial(model.pole_dec, centuries);
        double meridian = rotation_polynomial(model.meridian, days);
        for (const auto& term : model.terms)
        {
            const double angle = std::remainder(term[0] + centuries * (term[1] + centuries * term[2]), 360.0) * fiftyseventh;
            const double sine = std::sin(angle);
            ra += term[3] * sine;
            dec += term[4] * std::cos(angle);
            meridian += term[5] * sine;
        }

        // IAU angles use the ICRF equator. Solar System orbits use the local J2000 ecliptic.
        const auto in_scene = [&](const Point& icrf)
        {
            const Point ecliptic = rotate3D(icrf, center, ICRF_to_ecliptic.v, ICRF_to_ecliptic.a);
            return rotate3D(ecliptic, center, plane.v, -plane.a);
        };
        const Point pole = in_scene(Point::from_ra_dec(ra * fiftyseventh, dec * fiftyseventh, 1));
        const Point node = in_scene(Point::from_ra_dec((ra + 90) * fiftyseventh, 0, 1));
        model.equatorial_plane = align_points_3d(pole, yaxis, center);
        model.prime_meridian = rotate3D(node, center, pole, -std::remainder(meridian, 360.0) * fiftyseventh);
        const Point equatorial_node = rotate3D(node, center, model.equatorial_plane.v, model.equatorial_plane.a);
        const double node_angle = std::atan2(-equatorial_node.x, equatorial_node.z);
        if (!model.drift.empty())
        {
            const double emission_days = days - delay / oneday;
            const double west_longitude = feature_drift(model, J2000 + elapsed - delay / oneday);
            meridian = rotation_polynomial(model.texture_meridian, emission_days) - west_longitude - model.feature_longitude;
        }
        const double phase = std::remainder(node_angle + std::remainder(meridian, 360.0) * fiftyseventh, 2 * _pi);
        model.texture_phase = phase < 0 ? phase + 2 * _pi : phase;
        model.reference_plane = plane;
        model.evaluated_at = simnow;
        model.evaluated_light_time = delay;
    }
    location.equatorial_plane = model.equatorial_plane;
}

Point CelestialObject::prime_meridian_direction()
{
    if (rotation_model)
    {
        update_rotation_model();
        return rotation_model->prime_meridian;
    }
    const Point equatorial = Point::from_ra_dec(timeofday(), 0, 1);
    return rotate3D(equatorial, center, location.equatorial_plane.v, -location.equatorial_plane.a);
}

double alienorum::CelestialObject::timeofday()
{
    if (rotation_model)
    {
        update_rotation_model();
        double phase = std::fmod(rotation_model->texture_phase
            - (lon_J2000_offset - rotation_model->legacy_longitude_offset), 2 * _pi);
        return phase < 0 ? phase + 2 * _pi : phase;
    }
    if (!orbit || !is_tidal_locked())
    {
        double rads_sec = sidereal_rotational_period ? ((_pi * 2) / sidereal_rotational_period) : 0;
        double seconds_since_epoch = (simnow - J2000_TIME_T) + (((double)J2000 - epoch)*oneday);
        double result = rads_sec * seconds_since_epoch - lon_J2000_offset;
        _currTOD = fmod(result, _pi*2);

        if (orbit)
        {
            _currTOD += orbit->ascending_node;
            _currTOD += orbit->arg_periapsis;
            _currTOD += orbit->mean_anomaly;
        }
        _currTOD = fmod(_currTOD, _pi*2);
        if (_currTOD < 0) _currTOD += _pi*2;
    }

    return _currTOD;
}

double alienorum::CelestialObject::local_solar_time(double lon)
{
    CelestialObject *lcen = get_light_center();
    if (!lcen || lcen == this)
    {
        return -1.0;
    }

    Point star_rel = (lcen->location.galactic_center - location.galactic_center) * light_year * 1e+6
        + (lcen->location.system_center - location.system_center)
        + (lcen->location.local_position - location.local_position);

    if (star_rel.squared_magnitude() == 0)
    {
        return -1.0;
    }

    const double rotation_phase = timeofday();
    Point star_eq = rotate3D(star_rel, center, location.equatorial_plane.v, location.equatorial_plane.a);
    Point star_body = rotate3D(star_eq, center, yaxis, rotation_phase);
    double star_lon = find_angle(star_body.z, -star_body.x);
    double H = lon - star_lon;
    double solar_angle = std::fmod(H + _pi, _pi * 2);
    if (solar_angle < 0)
    {
        solar_angle += _pi * 2;
    }

    return solar_angle;
}

const Locale* CelestialObject::nearest_locale(double latitude, double longitude, double max_distance) const
{
    // Viewer coordinates are radians; locale coordinates are stored in degrees.
    if (!locales || !(volumetric_mean_radius > 0) || !std::isfinite(volumetric_mean_radius)
        || !std::isfinite(latitude) || !std::isfinite(longitude) || fabs(latitude) > _pi / 2
        || !std::isfinite(max_distance) || max_distance < 0) return nullptr;
    const Locale* closest = nullptr;
    double closest_distance = max_distance;
    for (int i = 0; i < nlocales; ++i)
    {
        const Locale& locale = locales[i];
        if (locale.name.empty() || !std::isfinite(locale.lat) || !std::isfinite(locale.lon) || fabs(locale.lat) > 90) continue;
        const double lat = locale.lat * fiftyseventh;
        const double dlat = (lat - latitude) / 2;
        const double dlon = (locale.lon * fiftyseventh - longitude) / 2;
        const double haversine = sin(dlat) * sin(dlat) + cos(latitude) * cos(lat) * sin(dlon) * sin(dlon);
        const double angle = 2 * asin(sqrt(std::clamp(haversine, 0.0, 1.0)));
        const double distance = volumetric_mean_radius * angle;
        if (distance <= closest_distance)
        {
            closest = &locale;
            closest_distance = distance;
        }
    }
    return closest;
}

int alienorum::CelestialObject::read_locales(std::string fn)
{
    locales_loaded = true;
    bool upside_down = map_inverted;
    std::fstream fs(fn, std::ios::in);
    if (fs)
    {
        json llocales;
        fs >> llocales;
        fs.close();

        for (auto& [planet, plocs] : llocales.items())
        {
            if (!strcmp(planet.c_str(), name))
            {
                int result = read_locales_json(plocs);

                if (upside_down)
                {
                    for (int i=0; i<nlocales; i++)
                    {
                        locales[i].lat = -locales[i].lat;
                        locales[i].lon = std::remainder(-locales[i].lon, 360.0);
                    }
                }

                return result;
            }
        }
    }
    return 0;
}

int alienorum::CelestialObject::read_locales_json(json fj)
{
    locales_loaded = true;
    if (locales) delete[] locales;
    int i, j=0, n = fj.size();
    locales = new Locale[n];
    nlocales = n;
    for (i=0; i<n; i++)
    {
        try
        {
            Locale l(fj[i]);
            locales[i] = l;
            j++;
        }
        catch (...)
        {
            std::cerr << "ERROR loading locale: " << fj.dump(4) << std::endl;
            locales[i].name = "";
            locales[i].lat = locales[i].lon = 0;
        }
    }
    return j;
}

CelestialObject *CelestialObject::get_light_center()
{
    const auto parent = [](CelestialObject* object) -> CelestialObject*
    {
        if (!object || object->typeclass() == class_star || !object->orbit) return nullptr;
        return object->orbit->center;
    };
    CelestialObject* object = this;
    CelestialObject* fast = this;
    while (object)
    {
        if (object->typeclass() == class_star) return object;
        object = parent(object);
        fast = parent(parent(fast));
        if (object && object == fast) return nullptr;
    }
    return nullptr;
}

double CelestialObject::viewer_magnitude(CelestialLocation seen_from)
{
    cel_obj_class cls = typeclass();
    if (cls == class_planet || cls == class_moon)       // TODO: Some hot jupiters are both reflective and self luminous.
    {
        std::cerr << "Called viewer_magnitude() on a non-self-luminous object." << std::endl;
        throw 0xbadc0de;
    }
    double r = seen_from.distance_to(location) / parsec / 10;
    double intrinsic = pow(magnbase, -absolute_magnitude);
    double apparent = intrinsic / (r*r);
    return -log(apparent) * invlogmagnbase;
}

double CelestialObject::distance_from_magnitudes(double apparent, double absolute)
{
    double flux = pow(magnbase, -apparent);
    double intrinsic = pow(magnbase, -absolute);
    double ratio = intrinsic / flux;
    return parsec * 10 * sqrt(ratio);
}

alienorum::Orbit::~Orbit()
{
    if (osculating) delete[] osculating;
}

bool alienorum::Orbit::read_osc_elements(std::string cel_name)
{
    num_osc = 0;
    std::string filename = std::string("ephemerides") + _FSSTR + cel_name + std::string(".txt");
    if (!file_exists(filename.c_str()))
    {
        std::string gzfilename = filename + std::string(".gz");
        if (file_exists(gzfilename.c_str()))
        {
            extract_archive(gzfilename.c_str());
        }
        if (!file_exists(filename.c_str())) return false;
    }

    delete[] osculating;
    osculating = OsculatingElement::read_from_file(filename, &num_osc);
    #ifdef DEBUG
    std::cout << "Read " << num_osc << " osculating ephemerides for " << cel_name << std::endl << std::flush;
    #endif
    return (num_osc > 0);
}

static const OsculatingElement* osculating_bracket(const Orbit& orbit, double epoch)
{
    const auto* first = orbit.osculating;
    if (!first || orbit.num_osc < 2) return nullptr;
    const auto* end = first + orbit.num_osc;
    if (!(epoch >= first->epoch && epoch <= (end - 1)->epoch)) return nullptr;

    const auto* upper = std::upper_bound(first, end, epoch,
        [](double date, const OsculatingElement& sample) { return date < sample.epoch; });
    return upper == end ? end - 2 : upper - 1;
}

void alienorum::Orbit::interpolate_osculating_e(double for_epoch, double &n, double &i, double &w, double &a, double &e, double &m, double &p, double& precn, double& procarg, double& effe)
{
    const auto* bracket = osculating_bracket(*this, for_epoch);
    if (!bracket)
    {
        // If no osculating parameters, just use mean.
        n       = ascending_node;
        i       = inclination;
        w       = arg_periapsis;
        a       = semimajor_axis;
        e       = eccentricity;
        m       = mean_anomaly;
        p       = period;
        precn   = prec_node;
        procarg = proc_argperi;
        effe    = epoch;
        return;
    }

    const auto j = bracket - osculating;
    double coeff1 = (for_epoch - osculating[j].epoch) / (osculating[j+1].epoch - osculating[j].epoch), coeff0 = 1.0 - coeff1;
    // n = coeff0 * osculating[j].ascending_node   + coeff1 * osculating[j+1].ascending_node;
    n = interpolate_angles(osculating[j].ascending_node, osculating[j+1].ascending_node, coeff1);
    i = coeff0 * osculating[j].inclination      + coeff1 * osculating[j+1].inclination;
    // w = coeff0 * osculating[j].arg_perifocus    + coeff1 * osculating[j+1].arg_perifocus;
    w = interpolate_angles(osculating[j].arg_perifocus, osculating[j+1].arg_perifocus, coeff1);
    a = coeff0 * osculating[j].semimajor_axis   + coeff1 * osculating[j+1].semimajor_axis;
    e = coeff0 * osculating[j].eccentricity     + coeff1 * osculating[j+1].eccentricity;
    // m = coeff0 * osculating[j].mean_anomaly     + coeff1 * osculating[j+1].mean_anomaly;
    m = 0; // interpolate_angles(osculating[j].mean_anomaly, osculating[j+1].mean_anomaly, coeff1);
    p = coeff0 * osculating[j].period           + coeff1 * osculating[j+1].period;
    precn = procarg = 0;
    double pdays = p / oneday;
    double T_peri_j1 = osculating[j+1].T_periapsis, T_peri_j1mp = T_peri_j1 - pdays, T_peri_j1pp = T_peri_j1 + pdays;
    if (     fabs(osculating[j].T_periapsis - T_peri_j1mp) < fabs(osculating[j].T_periapsis - T_peri_j1)) T_peri_j1 = T_peri_j1mp;
    else if (fabs(osculating[j].T_periapsis - T_peri_j1pp) < fabs(osculating[j].T_periapsis - T_peri_j1)) T_peri_j1 = T_peri_j1pp;
    effe = coeff0 * osculating[j].T_periapsis + coeff1 * T_peri_j1;
}

namespace
{
    struct OrbitalBasis
    {
        Point periapsis;
        Point transverse;
    };

    OrbitalBasis orbital_basis(double node, double inclination, double argperi)
    {
        const double cos_node = std::cos(node), sin_node = std::sin(node);
        const double cos_peri = std::cos(argperi), sin_peri = std::sin(argperi);
        const double cos_incl = std::cos(inclination), sin_incl = std::sin(inclination);
        return
        {
            Point(-sin_node * cos_peri - cos_node * sin_peri * cos_incl, sin_peri * sin_incl,
                   cos_node * cos_peri - sin_node * sin_peri * cos_incl),
            Point(sin_node * sin_peri - cos_node * cos_peri * cos_incl, cos_peri * sin_incl,
                  -cos_node * sin_peri - sin_node * cos_peri * cos_incl)
        };
    }

    struct OrbitalState
    {
        Point position;
        Point velocity;
    };

    bool usable_lunar_sample(const OsculatingElement& sample)
    {
        return std::isfinite(sample.semimajor_axis) && sample.semimajor_axis > 0
            && sample.eccentricity >= 0 && sample.eccentricity < 1
            && std::isfinite(sample.period) && sample.period > 0
            && std::isfinite(sample.mean_anomaly) && std::isfinite(sample.inclination)
            && std::isfinite(sample.ascending_node) && std::isfinite(sample.arg_perifocus);
    }

    OrbitalState propagate_sample(const OsculatingElement& sample, const OrbitalBasis& basis, double epoch)
    {
        const double rate = 2 * _pi / sample.period;
        const double eccentric = solve_Kepler(sample.mean_anomaly + rate * ((epoch - sample.epoch) * oneday),
            sample.eccentricity);
        const double c = std::cos(eccentric), s = std::sin(eccentric);
        const double axis = sample.semimajor_axis;
        const double minor_axis = axis * std::sqrt(1 - sample.eccentricity * sample.eccentricity);
        const double eccentric_rate = rate / (1 - sample.eccentricity * c);
        return
        {
            basis.periapsis * (axis * (c - sample.eccentricity)) + basis.transverse * (minor_axis * s),
            (basis.periapsis * (-axis * s) + basis.transverse * (minor_axis * c)) * eccentric_rate
        };
    }

    std::optional<Point> interpolate_lunar_position(const Orbit& orbit, double epoch)
    {
        const auto* bracket = osculating_bracket(orbit, epoch);
        if (!bracket || !usable_lunar_sample(bracket[0]) || !usable_lunar_sample(bracket[1])) return std::nullopt;

        const auto& left = bracket[0];
        const auto& right = bracket[1];
        const auto left_basis = orbital_basis(left.ascending_node, left.inclination, left.arg_perifocus);
        const auto right_basis = orbital_basis(right.ascending_node, right.inclination, right.arg_perifocus);
        if (epoch == left.epoch) return propagate_sample(left, left_basis, epoch).position;
        if (epoch == right.epoch) return propagate_sample(right, right_basis, epoch).position;

        const auto left_start = propagate_sample(left, left_basis, left.epoch);
        const auto right_start = propagate_sample(right, right_basis, left.epoch);
        const auto left_end = propagate_sample(left, left_basis, right.epoch);
        const auto right_end = propagate_sample(right, right_basis, right.epoch);
        const Point mean_position = (propagate_sample(left, left_basis, epoch).position
            + propagate_sample(right, right_basis, epoch).position) * 0.5;

        // The average of the two propagated conics follows the Moon's orbital motion.
        // Cubic Hermite interpolation of the residual matches the position and velocity
        // of the stored osculating state at both dates, including across adjacent intervals.
        const double span = (right.epoch - left.epoch) * oneday;
        const double t = (epoch - left.epoch) * oneday / span;
        const double u = 1 - t;
        const double blend = t * t * (1 + 2 * u);
        const Point start_residual = (left_start.position - right_start.position) * (1 - blend)
            + (left_start.velocity - right_start.velocity) * (span * t * u * u);
        const Point end_residual = (right_end.position - left_end.position) * blend
            - (right_end.velocity - left_end.velocity) * (span * t * t * u);
        return mean_position + (start_residual + end_residual) * 0.5;
    }
}

static void notify_orbit_statistics(CelestialObject* object)
{
    if (!object || object->seqno < 0) return;
    std::lock_guard<std::recursive_mutex> lock(catalog_mutex);
    if (!cels || object->seqno >= ncelobjs || cels[object->seqno] != object) return;
    invalidate_frame_objects();
    Planet::mark_host_statistics_dirty(object);
}

static double estimate_orbit_center_mass(CelestialObject* body)
{
    if (body->mass > 0) return body->mass;
    if (body->type == star) return static_cast<Star*>(body)->estimate_mass();

    double radius = body->volumetric_mean_radius;
    if (!(radius > 0) && (body->typeclass() == class_planet || body->typeclass() == class_moon))
    {
        static_cast<Planet*>(body)->estimate_radius();
        radius = body->volumetric_mean_radius;
    }
    if (!(radius > 0)) return 0;

    // Masses are in grams and radii are in metres.
    switch (body->type)
    {
        case hot_jupiter:
            return sphere_volume(radius) * hot_jupiter_density;
        case gas_giant:
        case ice_giant:
            return jupiter_mass * std::pow(radius / jupiter_radius, 3);
        case waterworld:
        case hycean:
            return 6 * earth_mass * std::pow(radius / (earth_radius * 1.7), 3);
        case icy:
            return 1.4819e26 * std::pow(radius / 2631200.0644, 3);
        case rocky:
        case lavaworld:
        case clearskies:
            return earth_mass * std::pow(radius / earth_radius, 3);
        default:
            return 0;
    }
}

void Orbit::compute_period(double mm)
{
    notify_orbit_statistics(center);
    if (!center) return;
    if (is_open()) { period = 0; return; }
    if (!(semimajor_axis > 0)) return;
    const double central_mass = estimate_orbit_center_mass(center);
    if (!(central_mass > 0) || !(central_mass + mm > 0)) return;
    center->mass = central_mass;
    period = 2 * _pi * sqrt(semimajor_axis * semimajor_axis * semimajor_axis / (G * (central_mass + mm)));
    assert(period >= 0);
}

void Orbit::compute_semimajor_axis(double mm)
{
    notify_orbit_statistics(center);
    if (!center || !(period > 0) || is_open()) return;
    const double central_mass = estimate_orbit_center_mass(center);
    if (!(central_mass > 0) || !(central_mass + mm > 0)) return;
    center->mass = central_mass;
    semimajor_axis = std::cbrt(G * (central_mass + mm) * period * period / (4 * _pi * _pi));
}

void Orbit::compute_center_mass(double mm)
{
    double a3_over_gm = period / (_pi+_pi);
    a3_over_gm *= a3_over_gm;
    double GM = semimajor_axis*semimajor_axis*semimajor_axis / a3_over_gm;
    center->mass = (GM / G) - mm;
}

std::string CelestialObject::RA_as_hms(double seen_equinox)
{
    return radians_to_hms(right_ascension - seen_equinox);
}

std::string CelestialObject::Decl_as_degms()
{
    return radians_to_degms(declination);
}

std::string CelestialObject::RA_as_hms(CelestialLocation seen_from, double seen_equinox)
{
    return radians_to_hms(RA_as_radians(seen_from, seen_equinox));
}

std::string CelestialObject::Decl_as_degms(CelestialLocation seen_from)
{
    return radians_to_degms(Decl_as_radians(seen_from));
}

void CelestialObject::RA_from_hms(std::string ra_hms)
{
    const char* c = ra_hms.c_str();
    int i, j=0;
    // Zero, so that a string missing a field -- "12:34", or an empty edit box -- reads as zero
    // rather than as whatever the stack was holding.
    double h = 0, m = 0, s = 0;

    for (i=0; c[i]; i++)
    {
        if (c[i] < '0' || c[i] > '9')
        {
            if (j & 1) j++;
            continue;
        }
        else if (!j) h = c[i] - '0';
        else if (j==1) h = h*10 + (c[i] - '0');
        else if (j==2) m = c[i] - '0';
        else if (j==3) m = m*10 + (c[i] - '0');
        else if (j==4) s = c[i] - '0';
        else if (j==5)
        {
            s = s*10 + atof(&c[i]);
            break;
        }

        j++;
    }

    right_ascension = (h + m/60 + s/3600) * 15 * fiftyseventh;
}

void CelestialObject::Decl_from_degms(std::string decl_degms)
{
    const char* c = decl_degms.c_str();
    // As above, and the sign with them: a declination written without one -- which is how a
    // northern declination is usually typed -- never assigned it at all.
    int i, j=0, sign = 1;
    double d = 0, m = 0, s = 0;

    for (i=0; c[i]; i++)
    {
        if (c[i] == '+')
        {
            sign = 1;
            continue;
        }
        else if (c[i] == '-')
        {
            sign = -1;
            continue;
        }
        else if (c[i] < '0' || c[i] > '9')
        {
            if (j & 1) j++;
            continue;
        }
        else if (!j) d = c[i] - '0';
        else if (j==1) d = d*10 + (c[i] - '0');
        else if (j==2) m = c[i] - '0';
        else if (j==3) m = m*10 + (c[i] - '0');
        else if (j==4) s = c[i] - '0';
        else if (j==5)
        {
            s = s*10 + atof(&c[i]);
            break;
        }

        j++;
    }

    declination = (d + m/60 + s/3600) * sign * fiftyseventh;
}

double CelestialObject::RA_as_radians(CelestialLocation seen_from, double seen_equinox)
{
    Point relloc = (location.galactic_center - seen_from.galactic_center) * light_year * 1e+6
        + (location.system_center - seen_from.system_center)
        + (location.local_position - seen_from.local_position);
    relloc = rotate3D(relloc, center, seen_from.equatorial_plane.v, seen_from.equatorial_plane.a);
    double result = std::fmod(find_angle(relloc.z, -relloc.x) - seen_equinox + azimuth_correction, _pi*2);
    if (result < 0) result += _pi*2;
    return result;
}

double CelestialObject::Decl_as_radians(CelestialLocation seen_from)
{
    Point relloc = (location.galactic_center - seen_from.galactic_center) * light_year * 1e+6
        + (location.system_center - seen_from.system_center)
        + (location.local_position - seen_from.local_position);
    relloc = rotate3D(relloc, center, seen_from.equatorial_plane.v, seen_from.equatorial_plane.a);
    double result = find_angle(sqrt(relloc.x*relloc.x+relloc.z*relloc.z), relloc.y);
    if (result > _pi/2) result -= _pi*2;
    return result;
}

double alienorum::CelestialObject::Decl_as_radians_refracted(CelestialLocation seen_from)
{
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();
    if (!airy_rock) return Decl_as_radians(seen_from);
    Point relloc = (location.galactic_center - seen_from.galactic_center) * light_year * 1e+6
        + (location.system_center - seen_from.system_center)
        + (location.local_position - seen_from.local_position);
    relloc = rotate3D(relloc, center, seen_from.equatorial_plane.v, seen_from.equatorial_plane.a);
    relloc = refract_true_point(relloc);
    double result = find_angle(sqrt(relloc.x*relloc.x+relloc.z*relloc.z), relloc.y);
    if (result > _pi/2) result -= _pi*2;
    return result;
}

std::string CelestialObject::scaled_distance(CelestialLocation fromwhere, bool is_low_orbit_sat)
{
    const double distance = location.distance_to(fromwhere);
    const double r = is_low_orbit_sat ? distance - volumetric_mean_radius : distance;
    double dispr = distance;
    const char* units = "m";

    if (r >= light_year * 1e9)
    {
        dispr = (r / light_year) * 1e-9;
        units = "Gly";
    }
    else if (r >= light_year * 1e6)
    {
        dispr = (r / light_year) * 1e-6;
        units = "Mly";
    }
    else if (r >= light_year)
    {
        dispr = r / light_year;
        units = "ly";
    }
    else if (r >= AU/10)
    {
        dispr = r / AU;
        units = "AU";
    }
    else
    {
        const double displayed_metres = r >= 950 ? r : distance;
        const auto unit = length_display_unit(displayed_metres, r >= 950 ? kilometres : metres);
        dispr = unit.from_base(displayed_metres);
        units = unit.symbol;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(5) << dispr << ' ' << units;
    return oss.str();
}

uint32_t alienorum::CelestialObject::texture_seed() const
{
    if (!rnd_seed)
    {
        // Reduce in floating point before conversion, including negative or large inputs.
        auto low_bits = [](double value) -> uint32_t
        {
            if (!std::isfinite(value)) return 0;
            double reduced = std::fmod(std::trunc(value), 4294967296.0);
            if (reduced < 0) reduced += 4294967296.0;
            return static_cast<uint32_t>(reduced);
        };
        auto positive_log = [](double value) { return value > 0 && std::isfinite(value) ? std::log(value) : 0.0; };
        uint32_t hash = low_bits(0xb0ad * positive_log(mass) + 0x1cea * positive_log(volumetric_mean_radius));
        if (orbit)
        {
            hash = low_bits(static_cast<double>(hash) + 0xeb00dae * positive_log(orbit->semimajor_axis)
                + (std::isfinite(orbit->arg_periapsis) ? 0xefac00ee * orbit->arg_periapsis : 0.0));
        }
        return hash;
    }
    return rnd_seed;
}

void alienorum::CelestialObject::randomize()
{
    rnd_seed = texture_seed();
    rng.seed(rnd_seed);
}

json CelestialObject::to_json()
{
    json towrite = json::object();
    towrite["absolute_magnitude"] = absolute_magnitude;
    towrite["BV_color"] = BV_color;
    if (is_bv_observed) towrite["is_bv_observed"] = true;
    towrite["declination"] = declination * fiftyseven;
    towrite["distance"] = distance / light_year;
    towrite["distance_known"] = distance_known;
    towrite["home_world"] = home_world;
    towrite["map_inverted"] = map_inverted;
    towrite["rnd_seed"] = rnd_seed;
    towrite["fictitious_map_height"] = fictitious_map_height;
    towrite["orbit_center_codes"] = orbit_center_codes;
    towrite["epoch"] = epoch;
    towrite["equinox"] = equinox * fiftyseven;
    towrite["obliquity"] = obliquity * fiftyseven;
    towrite["location"] = location.to_json();
    towrite["lon_J2000_offset"] = lon_J2000_offset*fiftyseven;
    if (rotation_model) towrite["rotation_model"] = rotation_model->source;
    if (manual_rotation) towrite["manual_rotation"] = true;
    towrite["mass"] = mass;

    // want these to alphabetize to the top.
    towrite["!name"] = name;
    if (!origname.size()) origname = name;
    towrite["!origname"] = origname;
    towrite["!origcenname"] = origcenname;

    towrite["oblateness"] = oblateness;
    if (orbit) towrite["orbit"] = orbit->to_json();
    // Written as the period in years, which is how the object editor states it and how a person
    // thinks of it -- 25,772 for Earth. Zero is not a period but the absence of one, and dividing
    // by it produced an infinity that nlohmann writes out as a bare null; the guard is the same
    // one dialogs.cpp and cat.cpp already put on this conversion.
    towrite["precession"] = precession ? (_pi * 2 / precession / oneyear) : 0;
    towrite["RI_color"] = RI_color;
    towrite["right_ascension"] = right_ascension * fiftyseven;
    towrite["sidereal_rotational_period"] = sidereal_rotational_period / oneday;
    // Kelvins. Written only when there is one, because zero is what the derivations that fill
    // this in -- Star::estimate_temperature(), Planet::equilibrium_temperature() -- read as
    // "nobody has established a temperature for this body, work one out". Saving a zero would
    // say the same thing, but saving nothing keeps it out of the files of bodies that have none.
    if (temperature) towrite["temperature"] = temperature;
    towrite["transparent_clouds"] = transparent_clouds;
    towrite["type"] = type;
    towrite["typeclass"] = typeclass();
    towrite["UB_color"] = UB_color;
    towrite["user_added"] = user_added;
    towrite["volumetric_mean_radius"] = volumetric_mean_radius;
    towrite["VR_color"] = VR_color;

    return towrite;
}

bool CelestialObject::from_json(const json& j)
{
    if (cels && seqno >= 0 && seqno < ncelobjs && cels[seqno] == this)
    {
        invalidate_frame_objects();
        Planet::mark_host_statistics_dirty(this);
    }
    home_world = j.value("home_world", false);
    map_inverted = j.value("map_inverted", false);
    rnd_seed = j.value("rnd_seed", 0);
    fictitious_map_height = j.value("fictitious_map_height", 768u);
    orbit_center_codes = j.value("orbit_center_codes", std::vector<std::string>{});
    try
    {
        std::string str;
        j.at("!name").get_to(str);
        if (str.size() >= name_max_len) str = str.substr(0, name_max_len-1);
        strcpy(name, str.c_str());
    } catch (...) { ; }
    try { j.at("!origname").get_to(origname); } catch (...) { ; }
    try { j.at("!origcenname").get_to(origcenname); } catch (...) { ; }
    try { j.at("typeclass").get_to(_class); } catch (...) { ; }
    try { j.at("absolute_magnitude").get_to(absolute_magnitude); } catch (...) { ; }
    const double supplied_bv = ocean_numeric(j, "BV_color");
    if (std::isfinite(supplied_bv)) BV_color = supplied_bv;
    is_bv_observed = std::isfinite(supplied_bv) && j.value("is_bv_observed", false);
    try { j.at("declination").get_to(declination); declination *= fiftyseventh; } catch (...) { ; }
    try { j.at("distance").get_to(distance); distance *= light_year; } catch (...) { ; }
    try { j.at("distance_known").get_to(distance_known); if (!distance_known && !distance) distance = 1e4+light_year; } catch (...) { ; }
    try { j.at("epoch").get_to(epoch); } catch (...) { ; }
    try { j.at("equinox").get_to(equinox); equinox *= fiftyseventh; } catch (...) { ; }
    try
    {
        j.at("obliquity").get_to(obliquity); obliquity *= fiftyseventh;
        known_poles = true;
    } catch (...) { ; }
    try
    {
        const json& j1 = j.at("location");
        location.from_json(j1);
    } catch (...) { ; }
    try { j.at("lon_J2000_offset").get_to(lon_J2000_offset); lon_J2000_offset *= fiftyseventh; } catch (...) { ; }
    try { j.at("mass").get_to(mass); } catch (...) { ; }
    try { j.at("oblateness").get_to(oblateness); } catch (...) { ; }
    try
    {
        const json& j1 = j.at("orbit");
        if (orbit) delete orbit;
        orbit = new Orbit();
        orbit->from_json(j1);
    } catch (...) { ; }

    try
    {
        j.at("precession").get_to(precession);
        precession = precession ? (_pi * 2 / (precession * oneyear)) : 0;
    } catch (...) { ; }
    try { j.at("RI_color").get_to(RI_color); } catch (...) { ; }
    try { j.at("right_ascension").get_to(right_ascension); right_ascension *= fiftyseventh; } catch (...) { ; }
    try
    {
        const auto& rotation = j.at("sidereal_rotational_period");
        if (rotation == "tidal")
        {
            if (orbit && orbit->period > 0) sidereal_rotational_period = orbit->period;
        }
        else
        {
            rotation.get_to(sidereal_rotational_period);
            sidereal_rotational_period *= oneday;
        }
    }
    catch (...) { ; }
    // A stated temperature stands: the derivations above return it unchanged rather than working
    // one out, which is the point of saving it -- a body whose temperature was measured, edited by
    // hand, or arrived at through a chain this session will not repeat comes back with it intact.
    try { j.at("temperature").get_to(temperature); } catch (...) { ; }
    try { j.at("transparent_clouds").get_to(transparent_clouds); } catch (...) { ; }
    try { j.at("TransparentClouds").get_to(transparent_clouds); } catch (...) { ; }
    try { j.at("type").get_to(type); } catch (...) { ; }
    try { j.at("UB_color").get_to(UB_color); } catch (...) { ; }
    try { j.at("user_added").get_to(user_added); } catch (...) { ; }
    try { j.at("volumetric_mean_radius").get_to(volumetric_mean_radius); } catch (...) { ; }
    try { j.at("VR_color").get_to(VR_color); } catch (...) { ; }

    // Blanks to copy-paste when adding a field here or to another class's from_json():
    //   plain:      try { j.at("").get_to(); } catch (...) { ; }
    //   object:     try { const json& j1 = j.at(""); .from_json(j1); } catch (...) { ; }
    //   object ptr: try { const json& j1 = j.at(""); = new (); ->from_json(j1); } catch (...) { ; }
    //   char[]:     try { std::string s; j.at("").get_to(s); strcpy(, s.c_str()); } catch (...) { ; }
    // TODO: Convert the char[] fields back to std::strings.

    estimated_poles = true;
    rotation_model.reset();
    manual_rotation = j.value("manual_rotation", false);
    if (const auto model = j.find("rotation_model"); model != j.end()) set_rotation_model(*model);

    return true;
}

void alienorum::CelestialObject::mark_all_maps_for_regen(bool discard_surface_bump)
{
    looked_for_maps = false;
    ignore_map_files = true;
    merged_day_cloud_gen = merged_day_surf_gen = merged_night_cloud_gen = merged_night_map_gen = 0;
    if (surf_map)
    {
        surf_map->mark_for_map_regen(this, discard_surface_bump);
    }
    if (cloud_map)
    {
        cloud_map->mark_for_map_regen(this);
    }
    if (night_map)
    {
        if (type != lavaworld && !has_real_maps && typeclass() != class_star)
        {
            delete night_map;
            night_map = nullptr;
        }
        else
        {
            night_map->mark_for_map_regen(this);
        }
    }
    if (merged_day_map)
    {
        delete merged_day_map;
        merged_day_map = nullptr;
    }
    if (merged_night_map)
    {
        delete merged_night_map;
        merged_night_map = nullptr;
    }
}

bool alienorum::CelestialObject::operator<(const CelestialObject &other) const          // Return true if this < other.
{
    // Group systems without comparing their centers recursively.
    if (cenobj != other.cenobj)
    {
        if (!cenobj || !other.cenobj) return cenobj == nullptr;
        if (cenobj->seqno != other.cenobj->seqno) return cenobj->seqno < other.cenobj->seqno;
        return std::less<const CelestialObject*>{}(cenobj, other.cenobj);
    }

    // Check class. Galaxy > star > planet/asteroid > moon > comet > artificial, reversed because we use this function for sort order.
    const cel_obj_class cls = typeclass(), ocls = other.typeclass();
    if (cls != ocls) return cls < ocls;

    // The system center comes first among bodies of the same class.
    if ((cenobj == this) != (cenobj == &other)) return cenobj == this;
    if (!orbit && other.orbit) return true;
    if (orbit && !other.orbit) return false;

    // An object without an orbital parent falls through to its own ordering fields.
    const CelestialObject* orbcen = orbit && orbit->center != this ? orbit->center : nullptr;
    const CelestialObject* oorbcen = other.orbit && other.orbit->center != &other ? other.orbit->center : nullptr;
    if (orbcen != oorbcen)
    {
        if (!orbcen || !oorbcen) return orbcen == nullptr;
        return *orbcen < *oorbcen;
    }

    // If same center of orbit, compare semimajor axes.
    const double sma = (orbit ? orbit->semimajor_axis : 0), osma = (other.orbit ? other.orbit->semimajor_axis : 0);
    if (fabs(sma - osma) > fmax(sma, osma)*1e-29) return sma < osma;

    // If somehow still same semimajor axes, compare masses first, then radii, then names.
    if (fabs(mass - other.mass) > fmax(mass, other.mass)*1e-29) return mass < other.mass;
    if (fabs(volumetric_mean_radius - other.volumetric_mean_radius) > fmax(volumetric_mean_radius, other.volumetric_mean_radius)*1e-29)
        return volumetric_mean_radius < other.volumetric_mean_radius;
    int namecmp = strcmp(name, other.name);
    return namecmp < 0;
}

void CelestialObject::update_orbit_location(double tmnow, Rotation* crp)
{
    if (!orbit || !orbit->center) return;
    if ((deleted = orbit->center->deleted)) return;           // assignment not comparison.
    location.galactic_center = orbit->center->location.galactic_center;
    location.system_center = orbit->center->location.system_center;
    if (!lock_system_plane) location.local_system_plane = orbit->center->location.local_system_plane;

    if (!orbit->period && !orbit->num_osc && !orbit->is_open())
    {
        if (!(orbit->semimajor_axis > 0)) orbit->semimajor_axis = location.distance_to(orbit->center->location);
        if (!(orbit->semimajor_axis > 0)) orbit->semimajor_axis = AU * 10;
        orbit->compute_period(mass);
    }

    double tmnow_as_epoch = (tmnow - J2000_TIME_T)/oneday + J2000;
    std::optional<Point> lunar_position;
    if (_class == class_moon && orbit->num_osc >= 2
        && !std::strcmp(name, "Moon") && !std::strcmp(orbit->center->name, "Earth"))
    {
        lunar_position = interpolate_lunar_position(*orbit, tmnow_as_epoch);
        // Earth.Moon uses the Solar System's J2000 ecliptic as its reference plane.
        if (lunar_position) crp = &orbit->center->location.local_system_plane;
    }

    double N, I, W, A, e, m, P, PN, PW, EFFE;
    orbit->interpolate_osculating_e(tmnow_as_epoch, N, I, W, A, e, m, P, PN, PW, EFFE);

    double rads_sec = sidereal_rotational_period ? ((_pi * 2) / sidereal_rotational_period) : 0;
    double seconds_since_epoch = (tmnow_as_epoch - EFFE)*oneday;

    _currTOD = rads_sec * seconds_since_epoch - lon_J2000_offset;

    if (orbit && is_tidal_locked())
    {
        _currTOD += N;
        _currTOD += W;
        _currTOD += m;
        _currTOD += _pi;
    }
    _currTOD = fmod(_currTOD, _pi*2);
    if (_currTOD < 0) _currTOD += _pi*2;

    rads_sec = P ? ((_pi * 2) / P) : 0;

    // Precess the ascending node and process the arg peri
    double node_adjustment = seconds_since_epoch * -PN;
    double peri_adjustment = seconds_since_epoch *  PW;
    double node = N + node_adjustment;
    double argperi = W + peri_adjustment;
    double x_plane, y_plane;

    if (e < 1)
    {
        // Calculate current Mean Anomaly
        _currM = m + rads_sec * seconds_since_epoch - node_adjustment - peri_adjustment;
        _currM = std::fmod(_currM, 2.0 * _pi);

        // Solve for Eccentric Anomaly
        double E = solve_Kepler(_currM, e);

        x_plane = A * (std::cos(E) - e);
        y_plane = A * std::sqrt(1.0 - e * e) * std::sin(E);
    }
    else
    {
        double mu = G * (orbit->center->mass ? orbit->center->mass : solar_mass);
        double q = orbit->periapsis_distance;
        if (q <= 0) q = A * std::abs(1.0 - e);
        if (q <= 0) q = AU;

        double T0 = orbit->T_periapsis ? orbit->T_periapsis : EFFE;
        double dt = (tmnow_as_epoch - T0) * oneday;

        if (e > 1)
        {
            double a = q / (e - 1.0);
            double n = std::sqrt(mu / (a*a*a));
            double H = solve_Kepler_hyperbolic(n * dt, e);
            _currM = n * dt;

            x_plane = a * (e - std::cosh(H));
            y_plane = a * std::sqrt(e*e - 1.0) * std::sinh(H);
        }
        else
        {
            double n = std::sqrt(mu / (2.0*q*q*q));
            double D = solve_Barker(n * dt);
            _currM = n * dt;

            x_plane = q * (1.0 - D*D);
            y_plane = 2.0 * q * D;
        }
    }

    Point orbit_position;
    if (lunar_position) orbit_position = *lunar_position;
    else
    {
        const auto basis = orbital_basis(node, I, argperi);
        orbit_position = basis.periapsis * x_plane + basis.transverse * y_plane;
    }

    const bool sky_orbit = !crp && _class == class_star && lock_system_plane &&
        (known_poles || orbit->heliocentric_inclination || orbit->heliocentric_node);
    Point sky_position;
    if (sky_orbit)
    {
        // Visual binary elements measure the node east from north in the plane of the sky.
        // The published node refers to the catalog sightline, fixed as the system moves.
        const double ra = orbit->center->right_ascension;
        const double dec = orbit->center->declination;
        const Point away = Point::from_ra_dec(ra, dec, 1);
        const Point east(-cos(ra), 0, -sin(ra));
        const Point north(sin(ra) * sin(dec), cos(dec), -cos(ra) * sin(dec));
        const double omega = orbit->heliocentric_node + node_adjustment;
        const double inclination = orbit->heliocentric_inclination;
        const Point along_node = north * cos(omega) + east * sin(omega);
        const Point across_node = east * cos(omega) - north * sin(omega);
        const Point along_motion = across_node * cos(inclination) + away * sin(inclination);
        const double cosw = std::cos(argperi), sinw = std::sin(argperi);
        sky_position = along_node * (x_plane * cosw - y_plane * sinw)
            + along_motion * (x_plane * sinw + y_plane * cosw);
        if (!location.orbital_plane.a && !location.orbital_plane.v.magnitude())
            location.orbital_plane = location.local_system_plane;
    }
    else if (_class != class_star || (!orbit->heliocentric_inclination && !orbit->heliocentric_node))
    {
        Point orbit_pole = yaxis;
        orbit_pole = rotate3D(orbit_pole, center, Point(std::sin(node), 0, -std::cos(node)), I);
        if (crp)
        {
            orbit_pole = rotate3D(orbit_pole, center, crp->v, -crp->a);
        }
        else
        {
            orbit_pole = rotate3D(orbit_pole, center, location.local_system_plane.v, -location.local_system_plane.a);
        }
        location.orbital_plane = align_points_3d(orbit_pole, yaxis, center);
    }
    else if (!location.orbital_plane.a && !location.orbital_plane.v.magnitude())
    {
        location.orbital_plane = location.local_system_plane;
    }

    const double seconds_since_equator_epoch = (tmnow_as_epoch - epoch) * oneday;
    equinox_eff = equinox - precession * seconds_since_equator_epoch;
    Point pole = yaxis;
    pole = rotate3D(pole, center, Point(sin(equinox_eff), 0, -cos(equinox_eff)), -obliquity);
    pole = rotate3D(pole, center, location.orbital_plane.v, -location.orbital_plane.a);
    if (!lock_equatorial_plane) location.equatorial_plane = align_points_3d(pole, yaxis, center);
    update_rotation_model();

    Point orb_pole = rotate3D(yaxis, center, location.orbital_plane.v, -location.orbital_plane.a);
    Point eq_pole  = rotate3D(yaxis, center, location.equatorial_plane.v, -location.equatorial_plane.a);
    orb_pole.scale(1);
    eq_pole.scale(1);
    Point ascending(orb_pole.y*eq_pole.z - orb_pole.z*eq_pole.y,
                    orb_pole.z*eq_pole.x - orb_pole.x*eq_pole.z,
                    orb_pole.x*eq_pole.y - orb_pole.y*eq_pole.x);

    double l_equinox_RA;
    if (ascending.magnitude() > 1e-9)
    {
        ascending = rotate3D(ascending, center, location.equatorial_plane.v, location.equatorial_plane.a);
        l_equinox_RA = find_angle(ascending.z, -ascending.x);
    }
    else l_equinox_RA = equinox_eff;
    if (fabs(equinox_RA - l_equinox_RA) > 0.01 * fiftyseventh) equinox_RA = l_equinox_RA;           // cache it so ra/dec lines don't jiggle in sky map mode.

    if (_class == class_moon && !crp)
    {
        std::cerr << "CelestialObject::update_orbit_location() called on moon " << name
            << " of planet " << orbit->center->name
            << " of star " << orbit->center->orbit->center->name
            << " without Laplace plane." << std::endl << std::flush;
        throw 0xbadc0de;
    }

    assert(!std::isnan(orbit_position.x) && !std::isnan(orbit_position.y) && !std::isnan(orbit_position.z));

    Point result;
    if (sky_orbit) result = sky_position;
    else if (crp) result = rotate3D(orbit_position, center, crp->v, -crp->a);
    else result = rotate3D(orbit_position, center, location.local_system_plane.v, -location.local_system_plane.a);

    location.local_position = result + orbit->center->location.local_position;
}

json Orbit::to_json()
{
    std::string cenname;
    if (center) cenname = center->name;
    json record =
    {
        {"center_name", cenname},
        {"ascending_node", ascending_node*fiftyseven},
        {"inclination", inclination*fiftyseven},
        {"semimajor_axis", semimajor_axis},
        {"eccentricity", eccentricity},
        {"arg_periapsis", arg_periapsis*fiftyseven},
        {"mean_anomaly", mean_anomaly*fiftyseven},
        {"epoch", epoch},
        {"period", period/oneday},
        {"periapsis_distance", periapsis_distance}
    };
    if (heliocentric_inclination) record["heliocentric_inclination"] = heliocentric_inclination*fiftyseven;
    if (heliocentric_node) record["heliocentric_node"] = heliocentric_node*fiftyseven;
    if (heliocentric_inclination_assumed) record["heliocentric_inclination_assumed"] = true;
    if (heliocentric_node_assumed) record["heliocentric_node_assumed"] = true;
    if (std::isfinite(host_spin_orbit_angle)) record["host_spin_orbit_angle"] = host_spin_orbit_angle * fiftyseven;
    if (prec_node) record["prec_node"] = prec_node*fiftyseven*oneyear;
    if (proc_argperi) record["proc_argperi"] = proc_argperi*fiftyseven*oneyear;
    if (T_periapsis) record["T_periapsis"] = T_periapsis;
    if (epoch_is_transit) record["epoch_is_transit"] = true;
    if (photocentric_semimajor_axis) record["photocentric_semimajor_axis"] = photocentric_semimajor_axis;
    if (laplace.a || laplace.v.x || laplace.v.y || laplace.v.z) record["laplace"] = laplace.to_json();
    return record;
}

bool Orbit::from_json(json j)
{
    T_periapsis = prec_node = proc_argperi = 0;
    epoch_is_transit = j.value("epoch_is_transit", false);
    photocentric_semimajor_axis = j.value("photocentric_semimajor_axis", 0.0);
    laplace = Rotation();
    try { j.at("center_name").get_to(center_name); } catch (...) { ; }
    try { j.at("ascending_node").get_to(ascending_node); ascending_node *= fiftyseventh; } catch (...) { ; }
    try { j.at("inclination").get_to(inclination); inclination *= fiftyseventh; } catch (...) { ; }
    heliocentric_inclination = j.value("heliocentric_inclination", 0.0) * fiftyseventh;
    heliocentric_node = j.value("heliocentric_node", 0.0) * fiftyseventh;
    heliocentric_inclination_assumed = j.value("heliocentric_inclination_assumed", false);
    heliocentric_node_assumed = j.value("heliocentric_node_assumed", false);
    host_spin_orbit_angle = j.value("host_spin_orbit_angle", double(NAN)) * fiftyseventh;
    try { j.at("semimajor_axis").get_to(semimajor_axis); } catch (...) { ; }
    try { j.at("eccentricity").get_to(eccentricity); } catch (...) { ; }
    try { j.at("arg_periapsis").get_to(arg_periapsis); arg_periapsis *= fiftyseventh; } catch (...) { ; }
    try { j.at("mean_anomaly").get_to(mean_anomaly); mean_anomaly *= fiftyseventh; } catch (...) { ; }
    try { j.at("epoch").get_to(epoch); } catch (...) { ; }
    try { j.at("period").get_to(period); period *= oneday; } catch (...) { ; }
    try { j.at("periapsis_distance").get_to(periapsis_distance); } catch (...) { ; }
    try { j.at("T_periapsis").get_to(T_periapsis); } catch (...) { ; }
    try { j.at("prec_node").get_to(prec_node); prec_node *= fiftyseventh / oneyear; } catch (...) { ; }
    try { j.at("proc_argperi").get_to(proc_argperi); proc_argperi *= fiftyseventh / oneyear; } catch (...) { ; }
    try
    {
        json j1 = j.at("laplace");
        laplace.from_json(j1);
    } catch (...) { ; }

    return true;
}

METHODDEF(void)
alienorum_jpeg_error_exit (j_common_ptr cinfo)
{
  my_error_ptr myerr = (my_error_ptr) cinfo->err;
  (*cinfo->err->output_message) (cinfo);
  longjmp(myerr->setjmp_buffer, 1);
}

namespace
{
    // Bilinear-resamples an equirectangular grid of bump/elevation values from one resolution to
    // another: longitude (x) wraps around, latitude (y) clamps at the poles rather than wrapping.
    // Used when a bump map file's resolution doesn't match its surface map's, so the mismatched
    // file can still be used (scaled to fit) instead of being rejected outright.
    void resample_equirect(const std::vector<double> &src, unsigned long src_w, unsigned long src_h,
        double *dst, unsigned long dst_w, unsigned long dst_h)
    {
        for (unsigned long y = 0; y < dst_h; y++)
        {
            double sy = (dst_h > 1) ? ((double)y * (src_h - 1) / (double)(dst_h - 1)) : 0.0;
            unsigned long y0 = (unsigned long)sy;
            unsigned long y1 = std::min(y0 + 1, src_h - 1);
            double fy = sy - y0;

            for (unsigned long x = 0; x < dst_w; x++)
            {
                double sx = (double)x * src_w / (double)dst_w;
                unsigned long x0 = (unsigned long)sx % src_w;
                unsigned long x1 = (x0 + 1) % src_w;
                double fx = sx - (unsigned long)sx;

                double v00 = src[y0*src_w + x0], v01 = src[y0*src_w + x1];
                double v10 = src[y1*src_w + x0], v11 = src[y1*src_w + x1];
                double v0 = v00 + (v01 - v00) * fx;
                double v1 = v10 + (v11 - v10) * fx;
                dst[y*dst_w + x] = v0 + (v1 - v0) * fy;
            }
        }
    }
}

bool Map::load_from_jpeg(std::string filename, bool as_bump, double bump_scale, double bump_offset)
{
    const double decode_scale = bump_scale == 0 ? 1 : bump_scale;
    if (!as_bump)
    {
        surface_materials.clear();
        active_caldera_floor.clear();
        procedurally_generated = false;
    }
    std::cout << "Loading " << filename << " as " << (as_bump ? "texture" : "bump") << "..." << std::endl;
    std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
    mtx.lock();
    struct jpeg_decompress_struct cinfo;
    struct my_jpeg_error_mgr jerr;
    FILE * infile;
    unsigned int row_stride;

    bool upside_down = mcel && mcel->map_inverted;

    bool bump_resample = false;
    unsigned long bump_src_w = 0, bump_src_h = 0;
    std::vector<double> bump_src_data;

    try
    {
        if ((infile = fopen(filename.c_str(), "rb")) == NULL)
        {
            fprintf(stderr, "can't open %s\n", filename.c_str());
            mtx.unlock();
            return false;
        }

        cinfo.err = jpeg_std_error(&jerr.pub);
        jerr.pub.error_exit = alienorum_jpeg_error_exit;

        if (setjmp(jerr.setjmp_buffer))
        {
            jpeg_destroy_decompress(&cinfo);
            fclose(infile);
            mtx.unlock();
            return false;
        }

        jpeg_create_decompress(&cinfo);
        jpeg_stdio_src(&cinfo, infile);
        (void) jpeg_read_header(&cinfo, TRUE);
        (void) jpeg_start_decompress(&cinfo);

        if (as_bump)
        {
            bump_src_w = cinfo.image_width;
            bump_src_h = cinfo.image_height;
            bump_resample = (image_height != bump_src_h || image_width != bump_src_w);
            if (bump_resample)
            {
                std::cout << "Resampling bump map (" << bump_src_w << "x" << bump_src_h
                    << ") to match surface map (" << image_width << "x" << image_height << ")." << std::endl;
                bump_src_data.resize((size_t)bump_src_w * bump_src_h);
            }
            else
            {
                bump_data = new double[allocated];
            }
        }
        else
        {
            image_height = cinfo.image_height;
            image_width = cinfo.image_width;
            lat_scale = lon_scale = image_width / (_pi * 2);
            inv_lat_scale = 1.0 / lat_scale;
            inv_lon_scale = 1.0 / lon_scale;
            long toalloc = image_height * image_width;
            std::cout << "Allocating " << toalloc << " pixels for " << filename << std::endl;
            red_data = new unsigned char[toalloc];
            green_data = new unsigned char[toalloc];
            blue_data = new unsigned char[toalloc];
            allocated = toalloc;
        }
    }
    catch (...)
    {
        mtx.unlock();
        return false;
    }
    mtx.unlock();

    row_stride = cinfo.output_width * cinfo.output_components;
    jpeg_image_buffer = (*cinfo.mem->alloc_sarray)
            ((j_common_ptr) &cinfo, JPOOL_IMAGE, row_stride, 1);

    // While a bump map is being resampled, indices below run over its own (mismatched)
    // resolution rather than the surface map's -- bump_src_data is sized for that geometry, and
    // gets remapped into bump_data (sized for the surface map) only after the full image is in.
    unsigned long bump_line_width = bump_resample ? bump_src_w : image_width;
    unsigned long bump_limit = bump_resample ? (bump_src_w * bump_src_h) : allocated;

    unsigned int i, j, i0, j0;
    while (cinfo.output_scanline < cinfo.output_height)
    {
        j0 = cinfo.output_scanline * (as_bump ? bump_line_width : image_width);
        (void) jpeg_read_scanlines(&cinfo, jpeg_image_buffer, 1);
        i0 = 0;
        for (i=0; i<row_stride; i+=cinfo.output_components)
        {
            j = j0 + i0;
            unsigned long limit = as_bump ? bump_limit : allocated;
            if (j >= limit) break;
            if (upside_down) j = limit-1-j;

            if (as_bump)
            {
                // Allow false color bump maps using the visual luminance as the elevation for better granularity
                double lum = (cinfo.output_components >= 3)
                    ? (   0.001137 * jpeg_image_buffer[0][i]
                        + 0.002196 * jpeg_image_buffer[0][i+1]
                        + 0.000588 * jpeg_image_buffer[0][i+2])
                    : (   0.003921 * jpeg_image_buffer[0][i]);   // 1/255, matching the RGB weights' sum
                double val = decode_scale * (lum - 0.5) + bump_offset;
                if (bump_resample) bump_src_data[j] = val;
                else bump_data[j] = val;
            }
            else if (cinfo.output_components >= 3)
            {
                red_data[j]   = jpeg_image_buffer[0][i];
                green_data[j] = jpeg_image_buffer[0][i+1];
                blue_data[j]  = jpeg_image_buffer[0][i+2];
            }
            else
            {
                red_data[j] = green_data[j] = blue_data[j] = jpeg_image_buffer[0][i];
            }
            i0++;
        }
    }

    (void) jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(infile);

    if (as_bump && bump_resample)
    {
        bump_data = new double[allocated];
        resample_equirect(bump_src_data, bump_src_w, bump_src_h, bump_data, image_width, image_height);
    }

    if (as_bump)
    {
        flat_bump_source.clear();
        calibrated_bump.clear();
    }
    if (as_bump && bump_scale == 0) rescale_bump(decode_scale, bump_offset, 0, bump_offset);
    else touch_gen();
    return true;
}

bool Map::load_from_png(std::string filename, bool as_bump, double bump_scale, double bump_offset)
{
    if (!as_bump)
    {
        surface_materials.clear();
        active_caldera_floor.clear();
        procedurally_generated = false;
    }
    std::cout << "Loading " << filename << " as " << (as_bump ? "bump" : "texture") << "..." << std::endl;
    std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
    mtx.lock();
    png_structp png_ptr;
    png_infop info_ptr;
    FILE *fp;

    bool upside_down = mcel && mcel->map_inverted;

    unsigned long bump_src_w = 0, bump_src_h = 0;
    bool bump_resample = false;
    std::vector<double> bump_src_data;

    try
    {    
        if ((fp = fopen(filename.c_str(), "rb")) == NULL)
        {
            mtx.unlock();
            return false;
        }

        png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING,
            nullptr, nullptr, nullptr);

        if (png_ptr == NULL)
        {
            fclose(fp);
            mtx.unlock();
            return false;
        }

        info_ptr = png_create_info_struct(png_ptr);
        if (info_ptr == NULL)
        {
            fclose(fp);
            png_destroy_read_struct(&png_ptr, NULL, NULL);
            mtx.unlock();
            return false;
        }

        if (setjmp(png_jmpbuf(png_ptr)))
        {
            /* Free all of the memory associated with the png_ptr and info_ptr */
            png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
            fclose(fp);
            /* If we get here, we had a problem reading the file */
            mtx.unlock();
            return false;
        }

        png_init_io(png_ptr, fp);
        png_read_png(png_ptr, info_ptr, 0, NULL);

        if (as_bump)
        {
            bump_src_w = png_get_image_width(png_ptr, info_ptr);
            bump_src_h = png_get_image_height(png_ptr, info_ptr);
            bump_resample = (image_height != bump_src_h || image_width != bump_src_w);
            if (bump_resample)
            {
                std::cout << "Resampling bump map (" << bump_src_w << "x" << bump_src_h
                    << ") to match surface map (" << image_width << "x" << image_height << ")." << std::endl;
                bump_src_data.resize((size_t)bump_src_w * bump_src_h);
            }
            else
            {
                bump_data = new double[allocated];
            }
        }
        else
        {
            image_height = png_get_image_height( png_ptr, info_ptr );
            image_width = png_get_image_width( png_ptr, info_ptr );
            lat_scale = (double)image_height / _pi;
            lon_scale = (double)image_width / (_pi * 2);
            inv_lat_scale = 1.0 / lat_scale;
            inv_lon_scale = 1.0 / lon_scale;
            // One byte per pixel per channel array: red_data/green_data/blue_data are indexed as a
            // plain width*height grid by idx_of()/export_rgba(), never by row byte-stride.
            long toalloc = image_height*image_width;
            std::cout << "Allocating " << toalloc << " pixels for " << filename << std::endl;
            red_data = new unsigned char[toalloc];
            green_data = new unsigned char[toalloc];
            blue_data = new unsigned char[toalloc];
            allocated = toalloc;
        }
    }
    catch (...)
    {
        mtx.unlock();
        return false;
    }
    mtx.unlock();

    const int bit_depth = png_get_bit_depth(png_ptr, info_ptr);
    const int channels = png_get_channels(png_ptr, info_ptr);
    const int bytes_per_pixel = channels * (bit_depth / 8);
    const bool gray16 = bit_depth == 16 && png_get_color_type(png_ptr, info_ptr) == PNG_COLOR_TYPE_GRAY;
    const bool native_scale = std::isnan(bump_scale);
    if (native_scale) bump_scale = gray16 ? 65535 : 20000;
    const double decode_scale = bump_scale == 0 ? 1 : bump_scale;

    png_bytepp row_pointers = png_get_rows(png_ptr, info_ptr);

    // Generated maps preserve categorical biomes in compressed PNG metadata.
    // Ordinary imported textures have no labels and retain the color fallback.
    if (!as_bump)
    {
        png_textp entries = nullptr;
        const int count = png_get_text(png_ptr, info_ptr, &entries, nullptr);
        for (int entry = 0; entry < count; entry++)
        {
            const png_text &text = entries[entry];
            if (text.key && text.text && std::strcmp(text.key, "Alienorum Procedural Texture v1") == 0)
            {
                procedurally_generated = std::strcmp(text.text, "1") == 0;
                continue;
            }
            if (std::strcmp(text.key, "Alienorum Surface Materials v1") != 0
                || !text.text) continue;
            std::vector<SurfaceMaterial> decoded(allocated);
            bool valid = true;
            size_t total = 0;
            const char *cursor = text.text, *end = text.text + text.text_length;
            while (cursor < end)
            {
                size_t run = 0;
                const auto number = std::from_chars(cursor, end, run);
                cursor = number.ptr;
                if (number.ec != std::errc() || end - cursor < 3 || cursor[0] != ':'
                    || cursor[1] < '0' || cursor[1] > '5' || cursor[2] != ';'
                    || run == 0 || run > allocated - total)
                {
                    valid = false;
                    break;
                }
                std::fill(decoded.begin() + total, decoded.begin() + total + run,
                    static_cast<SurfaceMaterial>(cursor[1] - '0'));
                total += run;
                cursor += 3;
            }
            if (!valid || total != allocated) continue;
            if (upside_down) std::reverse(decoded.begin(), decoded.end());
            surface_materials = std::move(decoded);
            // Continue so independent provenance metadata is read as well.
        }
    }

    // As with load_from_jpeg: while a bump map is being resampled, iteration runs over its own
    // (mismatched) resolution rather than the surface map's, into bump_src_data, which gets
    // remapped into bump_data (sized for the surface map) only after the full image is in.
    unsigned long iter_w = as_bump ? bump_src_w : image_width;
    unsigned long iter_h = as_bump ? bump_src_h : image_height;
    const auto pixel_at = [&](unsigned long x, unsigned long y)
    {
        if (upside_down) return &row_pointers[iter_h - 1 - y][(iter_w - 1 - x) * bytes_per_pixel];
        return &row_pointers[y][x * bytes_per_pixel];
    };

    if (bit_depth == 8 && (channels == 3 || channels == 4))
    {
        // RGB or RGBA
        unsigned long x, y, i=0;
        for (y=0; y<iter_h; y++)
        {
            for (x=0; x<iter_w; x++)
            {
                const auto pixel = pixel_at(x, y);

                if (as_bump)
                {
                    // Allow false color bump maps using the visual luminance as the elevation for better granularity
                    double val = decode_scale *
                            (( 0.001137 * pixel[0]
                             + 0.002196 * pixel[1]
                             + 0.000588 * pixel[2])
                             - 0.5) + bump_offset;
                    if (bump_resample) bump_src_data[i] = val;
                    else bump_data[i] = val;
                }
                else
                {
                    red_data[i] = pixel[0];
                    green_data[i] = pixel[1];
                    blue_data[i] = pixel[2];
                }
                i++;
            }
        }
        png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
        fclose(fp);
    }
    else if (bytes_per_pixel == 1 || gray16)
    {
        // With an explicit scale, a texture reused as relief follows its displayed luminance.
        bool texture_luminance = gray16 && as_bump && !native_scale && !bump_resample && has_rgb_data();
        for (unsigned long y = 0; y < iter_h && texture_luminance; ++y)
        {
            for (unsigned long x = 0; x < iter_w; ++x)
            {
                const auto value = pixel_at(x, y)[0];
                const auto index = y * iter_w + x;
                if (red_data[index] == value && green_data[index] == value && blue_data[index] == value) continue;
                texture_luminance = false;
                break;
            }
        }
        const bool full_precision = gray16 && !texture_luminance;
        unsigned long x, y, i=0;
        for (y=0; y<iter_h; y++)
        {
            for (x=0; x<iter_w; x++)
            {
                const auto pixel = pixel_at(x, y);

                if (as_bump)
                {
                    const double value = full_precision ? ((static_cast<unsigned int>(pixel[0]) << 8) | pixel[1]) / 65535.0
                        : pixel[0] / 255.0;
                    const double val = decode_scale * (value - 0.5) + bump_offset;
                    if (bump_resample) bump_src_data[i] = val;
                    else bump_data[i] = val;
                }
                else
                {
                    red_data[i] = green_data[i] = blue_data[i] = pixel[0];
                }
                i++;
            }
        }
        png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
        fclose(fp);
    }
    else
    {
        std::cerr << "Unsupported byte depth " << bytes_per_pixel << " for " << filename << std::endl;
        png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
        fclose(fp);
        return false;
    }

    if (as_bump && bump_resample)
    {
        bump_data = new double[allocated];
        resample_equirect(bump_src_data, bump_src_w, bump_src_h, bump_data, image_width, image_height);
    }

    if (as_bump)
    {
        flat_bump_source.clear();
        calibrated_bump.clear();
    }
    if (as_bump && bump_scale == 0) rescale_bump(decode_scale, bump_offset, 0, bump_offset);
    else touch_gen();
    return true;
}

bool Map::load_calibrated_bump(std::string filename, double bump_scale, double bump_offset)
{
    if (!image_width || !image_height || allocated < image_width * image_height) return false;
    ElevationGrid decoded;
    if (!decoded.load(filename, bump_scale, bump_offset, mcel && mcel->map_inverted)) return false;
    auto shading = std::make_unique<double[]>(allocated);
    for (unsigned long y = 0; y < image_height; ++y)
    {
        for (unsigned long x = 0; x < image_width; ++x)
        {
            shading[y * image_width + x] = decoded.sample(half_pi - y / lat_scale, x / lon_scale - _pi);
        }
    }
    delete[] bump_data;
    bump_data = shading.release();
    flat_bump_source.clear();
    calibrated_bump = std::move(decoded);
    touch_gen();
    return true;
}

void Map::rescale_bump(double old_scale, double old_offset, double scale, double offset)
{
    if (!has_bump_data() || (old_scale == scale && old_offset == offset)) return;
    const size_t pixels = image_width * image_height;
    if (!calibrated_bump.empty())
    {
        calibrated_bump.calibrate(scale, offset);
        if (old_scale == 0 && scale > 0)
        {
            for (unsigned long y = 0; y < image_height; ++y)
                for (unsigned long x = 0; x < image_width; ++x)
                    bump_data[y * image_width + x] = calibrated_bump.sample(half_pi - y / lat_scale, x / lon_scale - _pi);
            touch_gen();
            return;
        }
    }
    else if (scale == 0 && old_scale > 0)
    {
        flat_bump_source.resize(pixels);
        for (size_t i = 0; i < pixels; ++i)
            flat_bump_source[i] = (bump_data[i] - old_offset) / old_scale;
    }
    if (scale > 0 && flat_bump_source.size() == pixels)
    {
        for (size_t i = 0; i < pixels; ++i) bump_data[i] = offset + scale * flat_bump_source[i];
        std::vector<double>().swap(flat_bump_source);
    }
    else
    {
        const double ratio = old_scale > 0 ? scale / old_scale : 0;
        for (size_t i = 0; i < pixels; ++i) bump_data[i] = offset + ratio * (bump_data[i] - old_offset);
    }
    touch_gen();
}

bool Map::save_to_png(std::string filename, bool as_bump)
{
    if (as_bump && !calibrated_bump.empty()) return calibrated_bump.save(filename);
    if (!image_width || !image_height || image_width > PNG_UINT_31_MAX || image_height > PNG_UINT_31_MAX
        || image_width > std::numeric_limits<size_t>::max() / image_height
        || image_width * image_height > std::numeric_limits<size_t>::max() / 3
        || allocated < image_width * image_height
        || (as_bump ? !bump_data : (!red_data || !green_data || !blue_data)))
    {
        std::cerr << "Error: no map data to save." << std::endl;
        return false;
    }

    // Construct storage before setjmp so libpng errors return through normal C++ cleanup.
    std::vector<png_byte> buffer;
    std::vector<png_bytep> row_pointers;
    std::string material_text;
    try
    {
        buffer.resize(image_width * image_height * 3);
        row_pointers.resize(image_height);
        if (!as_bump && surface_materials.size() == image_width * image_height)
        {
            // Run lengths keep high-resolution biome metadata compact before zTXt compression.
            for (size_t index = 0; index < surface_materials.size();)
            {
                size_t end = index + 1;
                while (end < surface_materials.size() && surface_materials[end] == surface_materials[index]) end++;
                material_text += std::to_string(end - index) + ':'
                    + static_cast<char>('0' + static_cast<unsigned char>(surface_materials[index])) + ';';
                index = end;
            }
        }
    }
    catch (const std::exception&)
    {
        return false;
    }

    FILE *fp = fopen(filename.c_str(), "wb");
    if (!fp)
    {
        std::cerr << "Failed to open " << filename << " for writing." << std::endl;
        return false;
    }

    // Initialize the write struct
    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png_ptr)
    {
        fclose(fp);
        std::cerr << "Failed to initialize PNG write struct." << std::endl;
        return false;
    }

    // Initialize the info struct
    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr)
    {
        png_destroy_write_struct(&png_ptr, NULL);
        fclose(fp);
        std::cerr << "Failed to initialize PNG info struct." << std::endl;
        return false;
    }

    // Set up error handling (required by libpng)
    if (setjmp(png_jmpbuf(png_ptr)))
    {
        png_destroy_write_struct(&png_ptr, &info_ptr);
        fclose(fp);
        std::cerr << "Something went wrong." << std::endl;
        return false;
    }

    // Set up the output stream
    png_init_io(png_ptr, fp);

    // Configure image properties
    png_set_IHDR(
        png_ptr,
        info_ptr,
        image_width,
        image_height,
        8,                          // 8 bits per channel
        PNG_COLOR_TYPE_RGB,         // RGB3 channels (3 bytes per pixel)
        PNG_INTERLACE_NONE,
        PNG_COMPRESSION_TYPE_DEFAULT,
        PNG_FILTER_TYPE_DEFAULT
    );

    double bump_scale = 1;
    double bump_max = -1e209, bump_min = 1e209;
    const size_t pixels = image_width * image_height;
    const double* bump_pixels = flat_bump_source.size() == pixels ? flat_bump_source.data() : bump_data;
    if (as_bump)
    {
        for (size_t i = 0; i < pixels; ++i)
        {
            if (!std::isfinite(bump_pixels[i])) continue;
            bump_max = std::max(bump_max, bump_pixels[i]);
            bump_min = std::min(bump_min, bump_pixels[i]);
        }

        bump_scale = bump_max > bump_min ? 255.0 / (bump_max - bump_min) : 0;
    }

    // Populate the buffer with data.
    size_t row_stride = image_width * 3;               // 3 bytes per pixel for RGB3
    for (unsigned int y = 0; y < image_height; y++)
    {
        size_t iy = image_width*y;
        size_t ry = row_stride*y;
        for (unsigned int x = 0; x < image_width; x++)
        {
            size_t rx = x*3;
            if (as_bump)
            {
                const double value = bump_scale > 0 && std::isfinite(bump_pixels[iy + x])
                    ? std::clamp((bump_pixels[iy + x] - bump_min) * bump_scale, 0.0, 255.0) : 128;
                buffer[ry + rx] = buffer[ry + rx + 1] = buffer[ry + rx + 2] = value;
            }
            else
            {
                buffer[ry + rx   ] = red_data[iy + x];
                buffer[ry + rx +1] = green_data[iy + x];
                buffer[ry + rx +2] = blue_data[iy + x];
            }
        }
    }

    // Set up the row pointers to point to the buffer.
    for (unsigned int y = 0; y < image_height; y++)
    {
        row_pointers[y] = &buffer[y * row_stride];
    }

    // Preserve material identity without altering RGB or transparency in image viewers.
    if (!material_text.empty())
    {
        png_text text{};
        text.compression = PNG_TEXT_COMPRESSION_zTXt;
        text.key = const_cast<char*>("Alienorum Surface Materials v1");
        text.text = material_text.data();
        text.text_length = material_text.size();
        png_set_text(png_ptr, info_ptr, &text, 1);
    }

    if (!as_bump && procedurally_generated)
    {
        png_text provenance{};
        provenance.compression = PNG_TEXT_COMPRESSION_NONE;
        provenance.key = const_cast<char*>("Alienorum Procedural Texture v1");
        provenance.text = const_cast<char*>("1");
        provenance.text_length = 1;
        png_set_text(png_ptr, info_ptr, &provenance, 1);
    }

    // Write data to file
    png_write_info(png_ptr, info_ptr);
    png_write_image(png_ptr, row_pointers.data());
    png_write_end(png_ptr, NULL);

    // Clean up resources
    png_destroy_write_struct(&png_ptr, &info_ptr);
    return fclose(fp) == 0;
}

unsigned int Map::next_gen()
{
    static std::atomic<unsigned int> counter{0};
    return ++counter;
}

unsigned int Map::idx_of(double lat, double lon)
{
    if (!lat_scale) return idx_not_ready;

    lon = fmod(lon+_pi, _pi*2);
    if (lon < 0) lon += _pi*2;
    if (lat < -half_pi) lat = -half_pi;
    else if (lat > half_pi) lat = half_pi;

    if (!image_width || allocated < image_width) return idx_not_ready;

    double xf = lon * lon_scale, yf = (half_pi-lat) * lat_scale;

    if (!(xf >= 0)) xf = 0;                 // also catches NaN, which every comparison would fail
    if (!(yf >= 0)) yf = 0;

    unsigned long x0 = (unsigned long)floor(xf);
    unsigned long y1 = (unsigned long)ceil(yf);
    if (x0 >= image_width) x0 = image_width - 1;

    unsigned long last_row = (allocated - image_width) / image_width;
    if (y1 > last_row) y1 = last_row;

    return (unsigned int)(y1 * image_width + x0);
}

bool Map::active_caldera_at(double latitude, double longitude)
{
    if (generating_fic_texture || !is_complete() || active_caldera_floor.empty()) return false;
    const auto index = idx_of(latitude, longitude);
    return index < active_caldera_floor.size() && active_caldera_floor[index];
}

void alienorum::Map::resample_bump_data(unsigned int new_resolution)
{
    if (!has_bump_data()) return;
    if (image_height == new_resolution) return;
    generating_fic_texture = true;
    double scale = (double)image_height / new_resolution;
    double *bump_data_old = bump_data;
    long old_height = image_height, old_width = image_width;
    image_height = new_resolution;
    image_width = image_height * 2;
    long toalloc = image_height * image_width;
    bump_data = new double[toalloc];
    if (flat_bump_source.size() == static_cast<size_t>(old_width * old_height))
    {
        std::vector<double> source(toalloc);
        resample_equirect(flat_bump_source, old_width, old_height, source.data(), image_width, image_height);
        flat_bump_source.swap(source);
    }
    // std::cout << "Resample bump data from " << allocated << " to " << toalloc << std::endl;

    int octaves = 5;
    double lacunarity = 2.9, gain = 0.9, noise_scale = 2.9;


    unsigned long x, y;
    long iy, iy1, iynew, xo, yo, xo1, yo1;
    double oldx, oldy, iox, iox1, ioy, ioy1, b;
    double bump_scale = mcel
        ? ( (mcel->typeclass() == class_planet || mcel->typeclass() == class_moon)
            ? ((Planet*)mcel)->estimate_bump_scale()
            : 1)
        : 1;

    double u, v, theta, phi, nx, ny, nz;
    for (y = 0; y < image_height; y++)
    {
        oldy = scale * y;
        yo = floor(oldy);
        yo1 = ceil(oldy);
        ioy1 = oldy - floor(oldy);
        ioy = 1.0 - ioy1;

        if (yo1 >= old_height) yo1 = old_height - 1;            // clamp at pole

        iy = yo * old_width;
        iy1 = yo1 * old_width;
        iynew = y * image_width;

        // Convert screen pixel coordinates to spherical angles
        v = (double)y / image_height;
        theta = v * _pi; // Latitude angle from 0 to PI

        for (x = 0; x < image_width; x++)
        {
            oldx = scale * x;
            xo = floor(oldx);
            xo1 = ceil(oldx);
            iox1 = oldx - floor(oldx);
            iox = 1.0 - iox1;

            if (xo1 >= old_width) xo1 -= old_width;             // wraparound

            u = (double)x / image_width;
            phi = u * 2.0 * _pi; // Longitude angle from 0 to 2PI

            // Map 2D texture coordinates to a 3D Sphere surface to avoid seam/polar stretching
            nx = sin(theta) * cos(phi);
            ny = sin(theta) * sin(phi);
            nz = cos(theta);

            b   = iox * ioy * bump_data_old[iy + xo]
                + iox1 * ioy * bump_data_old[iy + xo1]
                + iox * ioy1 * bump_data_old[iy1 + xo]
                + iox1 * ioy1 * bump_data_old[iy1 + xo1]
                + bump_scale * 0.1 * fBm(nx * noise_scale, ny * noise_scale, nz * noise_scale, octaves, lacunarity, gain);
            bump_data[iynew + x] = b;
        }
    }

    #if 0
    // Smooth out the noise
    long xm1, xp1, ym1, yp1, iym1, iyp1, i;
    for (y = 0; y < image_height; y++)
    {
        iy = y * image_width;
        ym1 = y-1; if (ym1 < 0) ym1 = 0;
        yp1 = y+1; if (yp1 >= image_height) yp1 = image_height - 1;
        iym1 = ym1 * image_width;
        iyp1 = yp1 * image_width;
        for (x = 0; x < image_width; x++)
        {
            xm1 = x - 1; if (xm1 < 0) xm1 += image_width;
            xp1 = x + 1; if (xp1 >= image_width) xp1 -= image_width;

            b = ( bump_data[iy + x]
                + 0.5  * bump_data[iym1 + x]
                + 0.5  * bump_data[iyp1 + x]
                + 0.5  * bump_data[iy + xm1]
                + 0.5  * bump_data[iy + xp1]
                + 0.25 * bump_data[iym1 + xm1]
                + 0.25 * bump_data[iyp1 + xm1]
                + 0.25 * bump_data[iym1 + xp1]
                + 0.25 * bump_data[iyp1 + xp1]
                ) * 0.25;
            bump_data[iy + x] = b;
        }
    }
    #endif

    allocated = toalloc;
    delete[] bump_data_old;
    generating_fic_texture = false;
}

void Map::export_rgba(unsigned char *out) const
{
    unsigned long n = image_width * image_height;
    for (unsigned long i = 0; i < n; i++)
    {
        out[i*4+0] = red_data   ? red_data[i]   : 255;
        out[i*4+1] = green_data ? green_data[i] : 255;
        out[i*4+2] = blue_data  ? blue_data[i]  : 255;
        out[i*4+3] = 255;
    }
}

void Map::export_bump(float *out) const
{
    unsigned long n = image_width * image_height;
    for (unsigned long i = 0; i < n; i++)
        out[i] = bump_data ? (float)bump_data[i] : 0.0f;
}

std::array<unsigned long, 2> Map::bump_raster_size() const
{
    if (!calibrated_bump.empty()) return {calibrated_bump.get_width(), calibrated_bump.get_height()};
    if (!has_bump_data() || allocated < image_width * image_height) return {0, 0};
    return {image_width, image_height};
}

void Map::export_bump_raster(float* out) const
{
    const auto [width, height] = bump_raster_size();
    for (size_t i = 0; i < width * height; ++i)
    {
        const double value = calibrated_bump.empty() ? bump_data[i] : calibrated_bump.elevation_at_index(i);
        out[i] = std::isfinite(value) ? static_cast<float>(value) : 0;
    }
}

std::array<double, 2> Map::bump_elevation_range() const
{
    if (!has_bump_data()) return {0, 0};
    const auto [width, height] = bump_raster_size();
    std::array<double, 2> range{INFINITY, -INFINITY};
    for (size_t i = 0; i < width * height; ++i)
    {
        const double elevation = calibrated_bump.empty() ? bump_data[i] : calibrated_bump.elevation_at_index(i);
        const double value = std::isfinite(elevation) ? elevation : 0;
        range[0] = std::min(range[0], value);
        range[1] = std::max(range[1], value);
    }
    return width && height ? range : std::array<double, 2>{0, 0};
}

void Map::overlay_cloud_map(Map *clouds)
{
    if (!clouds || !clouds->is_complete() || !has_rgb_data())
    {
        return;
    }

    if (!inv_lat_scale && lat_scale)
    {
        inv_lat_scale = 1.0 / lat_scale;
    }
    if (!inv_lon_scale && lon_scale)
    {
        inv_lon_scale = 1.0 / lon_scale;
    }
    if (!lat_scale && image_height)
    {
        lat_scale = (double)image_height / _pi;
        inv_lat_scale = 1.0 / lat_scale;
    }
    if (!lon_scale && image_width)
    {
        lon_scale = (double)image_width / (_pi * 2);
        inv_lon_scale = 1.0 / lon_scale;
    }

    for (unsigned long y = 0; y < image_height; y++)
    {
        double lat = half_pi - (y + 0.5) * inv_lat_scale;
        for (unsigned long x = 0; x < image_width; x++)
        {
            double lon = (x + 0.5) * inv_lon_scale - _pi;
            RGB3 c_rgb = clouds->color_at(lat, lon);
            double alpha = fmin(1.0, fmax(0.0, c_rgb.luminance() / 255.0));
            if (alpha > 0.0)
            {
                unsigned long idx = y * image_width + x;
                double inv_a = 1.0 - alpha;
                red_data[idx] = (unsigned char)std::clamp((int)(red_data[idx] * inv_a + c_rgb.r), 0, 255);
                green_data[idx] = (unsigned char)std::clamp((int)(green_data[idx] * inv_a + c_rgb.g), 0, 255);
                blue_data[idx] = (unsigned char)std::clamp((int)(blue_data[idx] * inv_a + c_rgb.b), 0, 255);
            }
        }
    }
    touch_gen();
}

void Map::obscure_with_clouds(Map *clouds)
{
    if (!clouds || !clouds->is_complete() || !has_rgb_data())
    {
        return;
    }

    if (!inv_lat_scale && lat_scale)
    {
        inv_lat_scale = 1.0 / lat_scale;
    }
    if (!inv_lon_scale && lon_scale)
    {
        inv_lon_scale = 1.0 / lon_scale;
    }
    if (!lat_scale && image_height)
    {
        lat_scale = (double)image_height / _pi;
        inv_lat_scale = 1.0 / lat_scale;
    }
    if (!lon_scale && image_width)
    {
        lon_scale = (double)image_width / (_pi * 2);
        inv_lon_scale = 1.0 / lon_scale;
    }

    for (unsigned long y = 0; y < image_height; y++)
    {
        double lat = half_pi - (y + 0.5) * inv_lat_scale;
        for (unsigned long x = 0; x < image_width; x++)
        {
            double lon = (x + 0.5) * inv_lon_scale - _pi;
            RGB3 c_rgb = clouds->color_at(lat, lon);
            double alpha = fmin(1.0, fmax(0.0, c_rgb.luminance() / 255.0));
            if (alpha > 0.0)
            {
                unsigned long idx = y * image_width + x;
                double inv_a = 1.0 - alpha;
                red_data[idx]   = (unsigned char)std::clamp((int)(red_data[idx] * inv_a), 0, 255);
                green_data[idx] = (unsigned char)std::clamp((int)(green_data[idx] * inv_a), 0, 255);
                blue_data[idx]  = (unsigned char)std::clamp((int)(blue_data[idx] * inv_a), 0, 255);
            }
        }
    }
    touch_gen();
}

Map::~Map()
{
    if (red_data)
    {
        delete[] red_data;
        red_data = nullptr;
    }
    if (green_data)
    {
        delete[] green_data;
        green_data = nullptr;
    }
    if (blue_data)
    {
        delete[] blue_data;
        blue_data = nullptr;
    }
    if (bump_data)
    {
        delete[] bump_data;
        bump_data = nullptr;
    }
}

namespace
{
    constexpr unsigned char opaque_cloud_floor = 179;
}

bool Map::cloud_texture_has_gaps()
{
    if (!is_complete()) return false;
    if (cloud_gap_generation != gen)
    {
        cached_cloud_gaps = std::any_of(red_data, red_data + image_width * image_height,
            [](unsigned char opacity) { return opacity < opaque_cloud_floor; });
        cloud_gap_generation = gen;
    }
    return cached_cloud_gaps;
}

double Map::mean_cloud_opacity()
{
    if (!is_complete()) return 0;
    if (cloud_opacity_generation == gen) return cached_cloud_opacity;

    // Equal-area samples avoid giving polar pixels disproportionate weight.
    double opacity = 0;
    constexpr int rows = 16, columns = 32;
    for (int y = 0; y < rows; ++y)
    {
        const double latitude = asin(2.0 * (y + 0.5) / rows - 1.0);
        for (int x = 0; x < columns; ++x)
        {
            const double longitude = 2.0 * _pi * (x + 0.5) / columns - _pi;
            opacity += std::clamp(color_at(latitude, longitude).luminance() / 255.0, 0.0, 1.0);
        }
    }
    cached_cloud_opacity = opacity / (rows * columns);
    cloud_opacity_generation = gen;
    return cached_cloud_opacity;
}

bool Map::sync_phase_composite(Map* source, Map* clouds, bool night)
{
    if (!is_complete() || !source || !clouds || !water_phase || !water_phase->composite || water_phase->generation != gen
        || water_phase->source_generation != source->gen || water_phase->cloud_generation != clouds->gen) return false;
    const auto started = std::chrono::steady_clock::now();
    for (const auto& patch : source->water_phase_patches(water_phase->revision))
    {
        for (unsigned long y = patch.y; y < patch.y + patch.height; ++y)
            for (unsigned long x = patch.x; x < patch.x + patch.width; ++x)
            {
                const size_t index = y * image_width + x;
                RGB3 cloud = clouds->color_at(half_pi - (y + .5) * inv_lat_scale, (x + .5) * inv_lon_scale - _pi);
                const double alpha = std::clamp(cloud.luminance() / 255.0, 0.0, 1.0);
                red_data[index] = std::clamp(int(source->red_data[index] * (1 - alpha) + (night ? 12 * alpha : cloud.r)), 0, 255);
                green_data[index] = std::clamp(int(source->green_data[index] * (1 - alpha) + (night ? 18 * alpha : cloud.g)), 0, 255);
                blue_data[index] = std::clamp(int(source->blue_data[index] * (1 - alpha) + (night ? 36 * alpha : cloud.b)), 0, 255);
            }
        const auto key = SurfacePhase::key(patch.x / SurfacePhase::tile_width, patch.y / SurfacePhase::tile_height);
        auto& tile = water_phase->tiles[key];
        if (tile.rect.revision) water_phase->revisions.erase(tile.rect.revision);
        tile.rect = patch;
        water_phase->revisions[patch.revision] = key; water_phase->revision = patch.revision;
        if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(3)) break;
    }
    return true;
}

bool Map::create_merged_day(Map *surf, Map *clouds)
{
    if (!surf || !surf->has_rgb_data() || !clouds || !clouds->is_complete())
    {
        return false;
    }

    if (sync_phase_composite(surf, clouds, false)) return true;

    unsigned long w = surf->get_width();
    unsigned long h = surf->get_height();
    unsigned long toalloc = w * h;

    if (allocated != toalloc || !red_data || !green_data || !blue_data)
    {
        if (red_data)
        {
            delete[] red_data;
        }
        if (green_data)
        {
            delete[] green_data;
        }
        if (blue_data)
        {
            delete[] blue_data;
        }
        red_data = new unsigned char[toalloc];
        green_data = new unsigned char[toalloc];
        blue_data = new unsigned char[toalloc];
        allocated = toalloc;
    }

    image_width = w;
    image_height = h;
    lat_scale = (double)image_height / _pi;
    lon_scale = (double)image_width / (_pi * 2);
    inv_lat_scale = 1.0 / lat_scale;
    inv_lon_scale = 1.0 / lon_scale;

    for (unsigned long y = 0; y < image_height; y++)
    {
        double lat = half_pi - (y + 0.5) * inv_lat_scale;
        for (unsigned long x = 0; x < image_width; x++)
        {
            unsigned long idx = y * image_width + x;
            unsigned char sr = surf->red_data[idx];
            unsigned char sg = surf->green_data[idx];
            unsigned char sb = surf->blue_data[idx];

            double lon = (x + 0.5) * inv_lon_scale - _pi;
            RGB3 c_rgb = clouds->color_at(lat, lon);
            double alpha = fmin(1.0, fmax(0.0, c_rgb.luminance() / 255.0));
            if (alpha > 0.0)
            {
                double inv_a = 1.0 - alpha;
                sr = (unsigned char)std::clamp((int)(sr * inv_a + c_rgb.r), 0, 255);
                sg = (unsigned char)std::clamp((int)(sg * inv_a + c_rgb.g), 0, 255);
                sb = (unsigned char)std::clamp((int)(sb * inv_a + c_rgb.b), 0, 255);
            }

            red_data[idx] = sr;
            green_data[idx] = sg;
            blue_data[idx] = sb;
        }
    }

    touch_gen();
    water_phase = std::make_shared<SurfacePhase>();
    water_phase->generation = gen;
    water_phase->composite = true;
    water_phase->source_generation = surf->gen;
    water_phase->cloud_generation = clouds->gen;
    water_phase->revision = surf->water_phase_revision();
    return true;
}

bool Map::create_merged_night(Map *night, Map *clouds)
{
    if (!clouds || !clouds->is_complete())
    {
        return false;
    }

    if (night && sync_phase_composite(night, clouds, true)) return true;

    unsigned long w = 0, h = 0;
    if (night && night->has_rgb_data())
    {
        w = night->get_width();
        h = night->get_height();
    }
    else
    {
        w = clouds->get_width();
        h = clouds->get_height();
    }

    unsigned long toalloc = w * h;

    if (allocated != toalloc || !red_data || !green_data || !blue_data)
    {
        if (red_data)
        {
            delete[] red_data;
        }
        if (green_data)
        {
            delete[] green_data;
        }
        if (blue_data)
        {
            delete[] blue_data;
        }
        red_data = new unsigned char[toalloc];
        green_data = new unsigned char[toalloc];
        blue_data = new unsigned char[toalloc];
        allocated = toalloc;
    }

    image_width = w;
    image_height = h;
    lat_scale = (double)image_height / _pi;
    lon_scale = (double)image_width / (_pi * 2);
    inv_lat_scale = 1.0 / lat_scale;
    inv_lon_scale = 1.0 / lon_scale;

    bool has_night = (night && night->has_rgb_data());

    // Dark blue night equivalent for clouds over night side
    const double kNightCloudR = 12.0;
    const double kNightCloudG = 18.0;
    const double kNightCloudB = 36.0;

    for (unsigned long y = 0; y < image_height; y++)
    {
        double lat = half_pi - (y + 0.5) * inv_lat_scale;
        for (unsigned long x = 0; x < image_width; x++)
        {
            unsigned long idx = y * image_width + x;
            double nr = has_night ? night->red_data[idx] : 0.0;
            double ng = has_night ? night->green_data[idx] : 0.0;
            double nb = has_night ? night->blue_data[idx] : 0.0;

            double lon = (x + 0.5) * inv_lon_scale - _pi;
            RGB3 c_rgb = clouds->color_at(lat, lon);
            double alpha = fmin(1.0, fmax(0.0, c_rgb.luminance() / 255.0));
            if (alpha > 0.0)
            {
                double inv_a = 1.0 - alpha;
                nr = nr * inv_a + kNightCloudR * alpha;
                ng = ng * inv_a + kNightCloudG * alpha;
                nb = nb * inv_a + kNightCloudB * alpha;
            }

            red_data[idx] = (unsigned char)std::clamp((int)nr, 0, 255);
            green_data[idx] = (unsigned char)std::clamp((int)ng, 0, 255);
            blue_data[idx] = (unsigned char)std::clamp((int)nb, 0, 255);
        }
    }

    touch_gen();
    water_phase = std::make_shared<SurfacePhase>();
    water_phase->generation = gen; water_phase->composite = true;
    water_phase->source_generation = night ? night->gen : 0; water_phase->cloud_generation = clouds->gen;
    water_phase->revision = night ? night->water_phase_revision() : 0;
    return true;
}

namespace
{
#if PERF_P035
    struct UniformMemo
    {
        const Map* owner = nullptr;
        unsigned int generation = 0;
        std::uint64_t key = 0;
        std::uint32_t value = 0;
    };
    thread_local std::array<UniformMemo, 64> uniform_nodes;
    thread_local std::array<UniformMemo, 256> uniform_footprints;
    thread_local size_t uniform_node_hits = 0, uniform_footprint_hits = 0;
    size_t uniform_slot(const Map* owner, std::uint64_t key, size_t mask)
    {
        return (key ^ (key >> 11) ^ (key >> 23) ^ (reinterpret_cast<std::uintptr_t>(owner) >> 4)) & mask;
    }
    void forget_uniform_owner(const Map* owner)
    {
        for (auto& entry : uniform_nodes) if (entry.owner == owner) entry.owner = nullptr;
        for (auto& entry : uniform_footprints) if (entry.owner == owner) entry.owner = nullptr;
    }
#endif
}

std::pair<size_t, size_t> alienorum::surface_uniform_cache_hits()
{
#if PERF_P035
    return {uniform_node_hits, uniform_footprint_hits};
#else
    return {0, 0};
#endif
}

std::uint32_t Map::uniform_region(unsigned long left, unsigned long top, int level)
{
    const unsigned long first = top * image_width + left;
    const std::uint64_t key = (std::uint64_t(first) << 6) | level;
#if PERF_P035
    UniformMemo* memo = nullptr;
    // One 8x8 leaf or less is cheaper through the original hierarchy.
    if (level && allocated > 64 && !surface_uniform_reference)
    {
        memo = &uniform_nodes[uniform_slot(this, key, uniform_nodes.size() - 1)];
        if (memo->owner == this && memo->generation == surface_revision() && memo->key == key)
        {
            ++uniform_node_hits;
            return memo->value;
        }
    }
    const auto remember = [&](std::uint32_t value)
    {
        if (memo) *memo = {this, surface_revision(), key, value};
        return value;
    };
#else
    const auto remember = [](std::uint32_t value) { return value; };
#endif
    const std::uint32_t material = static_cast<std::uint32_t>(phase_material(left, top,
        surface_materials.size() == allocated ? surface_materials[first] : SurfaceMaterial::unknown));
    const std::uint32_t target = red_data[first] | (std::uint32_t(green_data[first]) << 8)
        | (std::uint32_t(blue_data[first]) << 16) | (material << 24);
    if (!level) return target;
    const auto found = uniform_regions.find(key);
    if (found != uniform_regions.end()) return remember(found->second);
    const unsigned long size = 1ul << level;
    const unsigned long step = level == 6 ? 8 : 1;
    std::uint32_t result = target;
    for (unsigned long row = top; row < std::min(image_height, top + size); row += step)
    {
        for (unsigned long col = left; col < std::min(image_width, left + size); col += step)
        {
            if (uniform_region(col, row, level == 6 ? 3 : 0) != target)
            {
                result = UINT32_MAX;
                break;
            }
        }
        if (result == UINT32_MAX) break;
    }
    // Bound memory even after a long journey over a high-resolution world.
    if (uniform_regions.size() >= 16384) uniform_regions.clear();
    uniform_regions.emplace(key, result);
    return remember(result);
}

bool Map::region_matches(unsigned long left, unsigned long top, unsigned long right, unsigned long bottom,
    unsigned long tile_left, unsigned long tile_top, int level, std::uint32_t target)
{
    const unsigned long size = 1ul << level;
    if (tile_left > right || tile_top > bottom || tile_left + size <= left || tile_top + size <= top) return true;
    const std::uint32_t signature = uniform_region(tile_left, tile_top, level);
    if (signature == target) return true;
    if (!level || (tile_left >= left && tile_top >= top
        && std::min(image_width, tile_left + size) <= right + 1
        && std::min(image_height, tile_top + size) <= bottom + 1)) return false;
    const int child = level == 6 ? 3 : 0;
    const unsigned long step = 1ul << child;
    for (unsigned long row = tile_top; row < std::min(image_height, tile_top + size); row += step)
    {
        for (unsigned long col = tile_left; col < std::min(image_width, tile_left + size); col += step)
        {
            if (!region_matches(left, top, right, bottom, col, row, child, target)) return false;
        }
    }
    return true;
}

bool Map::color_within_cap(double lat, double lon, double angle, RGB3 &color, bool allow_equal_pixels)
{
    if (generating_fic_texture || !is_complete() || !allocated
        || !std::isfinite(lat) || !std::isfinite(lon) || !std::isfinite(angle)
        || angle < 0 || fabs(lat) + angle >= half_pi) return false;

    // A spherical cap fits inside this latitude/longitude rectangle. Decline at
    // poles and the date line so pixel indices remain monotonic across it.
    const double longitude_span = angle / cos(fabs(lat) + angle);
    double wrapped = fmod(lon + _pi, 2 * _pi);
    if (wrapped < 0) wrapped += 2 * _pi;
    if (wrapped <= longitude_span || wrapped + longitude_span >= 2 * _pi) return false;
    const double center = wrapped - _pi;
    const unsigned int first = idx_of(lat + angle, center - longitude_span);
    const unsigned int last = idx_of(lat - angle, center + longitude_span);
    if (first == idx_not_ready || first >= allocated || last >= allocated) return false;
    color = RGB3(red_data[first], green_data[first], blue_data[first]);
    if (first != last)
    {
        if (!allow_equal_pixels) return false;
        const unsigned long left = first % image_width, right = last % image_width;
        const unsigned long top = first / image_width, bottom = last / image_width;
        if (left > right || top > bottom) return false;
        const unsigned int revision = surface_revision();
        if (uniform_region_generation != revision)
        {
            uniform_regions.clear();
            uniform_region_generation = revision;
#if PERF_P035
            if (allocated > 64) forget_uniform_owner(this);
#endif
        }
#if PERF_P035
        const std::uint64_t footprint_key = (std::uint64_t(first) << 32) | last;
        UniformMemo* memo = nullptr;
        if (allocated > 64 && !surface_uniform_reference)
        {
            memo = &uniform_footprints[uniform_slot(this, footprint_key, uniform_footprints.size() - 1)];
            if (memo->owner == this && memo->generation == surface_revision() && memo->key == footprint_key)
            {
                ++uniform_footprint_hits;
                return memo->value != 0;
            }
        }
        const auto remember = [&](bool value)
        {
            if (memo) *memo = {this, surface_revision(), footprint_key, value ? 1u : 0u};
            return value;
        };
#else
        const auto remember = [](bool value) { return value; };
#endif
        const std::uint32_t target = uniform_region(left, top, 0);
        for (unsigned long row = top / 64 * 64; row <= bottom; row += 64)
        {
            for (unsigned long column = left / 64 * 64; column <= right; column += 64)
            {
                if (!region_matches(left, top, right, bottom, column, row, 6, target)) return remember(false);
            }
        }
        return remember(true);
    }
    return true;
}

unsigned int Map::surface_revision() const
{
    return gen ^ static_cast<unsigned int>(water_phase_revision() * 2654435761u);
}

uint64_t Map::water_phase_revision() const
{
    return water_phase && water_phase->generation == gen ? water_phase->revision : 0;
}

SurfaceMaterial Map::phase_material(unsigned long column, unsigned long row, SurfaceMaterial base) const
{
    if (!water_phase || water_phase->generation != gen || water_phase->composite) return base;
    const auto found = water_phase->tiles.find(SurfacePhase::key(column / SurfacePhase::tile_width,
        row / SurfacePhase::tile_height));
    if (found == water_phase->tiles.end() || !found->second.rect.revision)
    {
        if (base == SurfaceMaterial::vegetation && initial_surface_climate && initial_climate_generation == gen)
        {
            const double lat = half_pi - row / lat_scale, lon = column / lon_scale - _pi;
            const double elevation = bump_data ? bump_data[row * image_width + column] : 0;
            const auto state = local_surface_state(*initial_surface_climate, -cos(lat)*cos(lon), -cos(lat)*sin(lon),
                sin(lat), elevation, false, water_phase->salinity, water_phase->pressure);
            if (state.ice >= .5) return SurfaceMaterial::frost;
        }
        return base;
    }
    const auto& tile = found->second;
    const size_t index = (row - tile.rect.y) * tile.rect.width + column - tile.rect.x;
    if (index < tile.pixels.size()) return static_cast<SurfaceMaterial>(tile.pixels[index].material);
    if (index < tile.packed.size() / SurfacePhasePixel::packed_bytes)
    {
        const auto* bytes = tile.packed.data() + index * SurfacePhasePixel::packed_bytes;
        float ice = 0;
        std::memcpy(&ice, bytes + 11, sizeof(float));
        return (bytes[10] & 4) || ice >= .5 ? ((bytes[10] & 2) ? SurfaceMaterial::ice : SurfaceMaterial::frost)
            : (bytes[10] & 2) ? ((bytes[10] & 16) ? SurfaceMaterial::ground : SurfaceMaterial::water) : static_cast<SurfaceMaterial>(bytes[9]);
    }
    return base;
}

std::pair<RGB3, SurfaceMaterial> Map::underlying_surface_at(double latitude, double longitude)
{
    const auto index = idx_of(latitude, longitude);
    if (index == idx_not_ready || index >= allocated) return {RGB3(0, 0, 0), SurfaceMaterial::unknown};
    auto material = surface_materials.size() == allocated ? surface_materials[index] : SurfaceMaterial::unknown;
    if (water_phase && water_phase->generation == gen)
        material = static_cast<SurfaceMaterial>(water_phase->original_material(index % image_width,
            index / image_width, static_cast<unsigned char>(material)));
    if (material == SurfaceMaterial::ice) material = SurfaceMaterial::water;
    if (material == SurfaceMaterial::frost) material = SurfaceMaterial::ground;
    return {original_phase_color(index % image_width, index / image_width), material};
}

bool Map::phase_ocean_at(double latitude, double longitude)
{
    if (!water_phase || water_phase->generation != gen) return false;
    const auto index = idx_of(latitude, longitude);
    return index != idx_not_ready && index < allocated
        && water_phase->underlying_ocean(index % image_width, index / image_width);
}

LocalSurfaceState Map::surface_state_at(double latitude, double longitude, const LocalClimate& climate,
    double salinity, double pressure, bool use_current_climate)
{
    const auto index = idx_of(latitude, longitude);
    if (index == idx_not_ready || index >= allocated)
        return local_surface_state(climate, -cos(latitude)*cos(longitude), -cos(latitude)*sin(longitude),
            sin(latitude), climate.sea_level_m, false, salinity, pressure);
    const auto column = index % image_width, row = index / image_width;
    const auto material = surface_materials.size() == allocated ? surface_materials[index] : SurfaceMaterial::unknown;
    const auto original = water_phase && water_phase->generation == gen
        ? static_cast<SurfaceMaterial>(water_phase->original_material(column, row, static_cast<unsigned char>(material))) : material;
    const double elevation = bump_data ? bump_data[index] : 0;
    const bool ocean = original == SurfaceMaterial::water || original == SurfaceMaterial::ice
        || phase_ocean_at(latitude, longitude)
        || ((original == SurfaceMaterial::unknown || (procedurally_generated && original == SurfaceMaterial::ground))
            && climate.water_fraction > 0 && elevation <= climate.sea_level_m);
    if (use_current_climate)
    {
        // Surface textures and phase tiles have their own publication times.
        return local_surface_state(climate, -cos(latitude)*cos(longitude), -cos(latitude)*sin(longitude),
            sin(latitude), elevation, ocean, salinity, pressure);
    }
    // Use the same cell and representative coordinates as texture publication.
    const double lat = half_pi - row / lat_scale, lon = column / lon_scale - _pi;
    const LocalClimate& prepared = initial_surface_climate && initial_climate_generation == gen
        ? *initial_surface_climate : climate;
    auto result = local_surface_state(prepared, -cos(lat)*cos(lon), -cos(lat)*sin(lon), sin(lat),
        elevation, ocean, salinity, pressure);
    if (!water_phase || water_phase->generation != gen) return result;
    const auto found = water_phase->tiles.find(SurfacePhase::key(column / SurfacePhase::tile_width, row / SurfacePhase::tile_height));
    if (found == water_phase->tiles.end() || !std::isfinite(found->second.epoch)) return result;
    const auto& tile = found->second;
    const size_t offset = (row - tile.rect.y) * tile.rect.width + column - tile.rect.x;
    SurfacePhasePixel pixel;
    if (offset < tile.pixels.size()) pixel = tile.pixels[offset];
    else if (offset < tile.packed.size() / SurfacePhasePixel::packed_bytes)
    {
        const auto* bytes = tile.packed.data() + offset * SurfacePhasePixel::packed_bytes;
        pixel.ocean = bytes[10] & 2; pixel.frozen_surface = bytes[10] & 4; pixel.active = bytes[10] & 8; pixel.evaporated = bytes[10] & 16;
        std::memcpy(&pixel.ice, bytes + 11, sizeof(float));
        std::memcpy(&pixel.energy, bytes + 15, sizeof(double));
        std::memcpy(&pixel.temperature, bytes + 23, sizeof(float));
    }
    if (!std::isfinite(pixel.temperature)) return result;
    result.temperature = pixel.temperature; result.ice = pixel.ice; result.energy = pixel.energy;
    result.ocean = pixel.ocean; result.frozen_surface = pixel.frozen_surface; result.evaporated_surface = pixel.evaporated;
    result.liquid = pixel.ocean && !pixel.frozen_surface && !pixel.evaporated ? 1 - pixel.ice : 0;
    result.vegetation_active = pixel.active;
    return result;
}

uint64_t Map::water_phase_near(double latitude, double longitude, double radius_m, double distance_m) const
{
    if (!water_phase || water_phase->generation != gen || !(radius_m > 0)) return 0;
    auto& state = *water_phase;
    const bool same = state.focus_lat == latitude && state.focus_lon == longitude
        && state.focus_radius == radius_m && state.focus_distance == distance_m;
    uint64_t value = same ? state.focus_revision : 0;
    for (const auto& rect : state.recent)
    {
        if (same && rect.revision <= state.focus_checked) continue;
        const double lat = half_pi - (rect.y + rect.height * .5) / lat_scale;
        const double lon = (rect.x + rect.width * .5) / lon_scale - _pi;
        const double dlat = sin((lat - latitude) * .5), dlon = sin((lon - longitude) * .5);
        const double separation = 2 * asin(sqrt(std::clamp(dlat * dlat + cos(lat) * cos(latitude) * dlon * dlon, 0.0, 1.0)));
        const double padding = rect.height / lat_scale + rect.width / lon_scale;
        if (separation <= distance_m / radius_m + padding) value = std::max(value, rect.revision);
    }
    state.focus_lat = latitude; state.focus_lon = longitude; state.focus_radius = radius_m; state.focus_distance = distance_m;
    state.focus_checked = state.revision; state.focus_revision = value;
    return value;
}

bool Map::next_water_phase_patch(uint64_t after, SurfacePhaseRect& rect) const
{
    if (!water_phase || water_phase->generation != gen) return false;
    const auto next = water_phase->revisions.upper_bound(after);
    if (next == water_phase->revisions.end()) return false;
    const auto tile = water_phase->tiles.find(next->second);
    if (tile == water_phase->tiles.end()) return false;
    rect = tile->second.rect;
    return true;
}

std::vector<SurfacePhaseRect> Map::water_phase_patches(uint64_t after, size_t pixels) const
{
    std::vector<SurfacePhaseRect> result;
    SurfacePhaseRect rect;
    size_t count = 0;
    while (result.size() < 3840 && next_water_phase_patch(after, rect))
    {
        if (count + rect.width * rect.height > pixels) break;
        result.push_back(rect);
        count += rect.width * rect.height;
        after = rect.revision;
    }
    return result;
}

RGB3 Map::original_phase_color(unsigned long column, unsigned long row) const
{
    if (water_phase && water_phase->generation == gen)
    {
        const auto found = water_phase->tiles.find(SurfacePhase::key(column / SurfacePhase::tile_width, row / SurfacePhase::tile_height));
        if (found != water_phase->tiles.end())
        {
            const auto& tile = found->second;
            const size_t index = (row - tile.rect.y) * tile.rect.width + column - tile.rect.x;
            if (index < tile.pixels.size())
            {
                const auto& color = tile.pixels[index].original;
                return RGB3(color[0], color[1], color[2]);
            }
            if (index < tile.packed.size() / SurfacePhasePixel::packed_bytes)
            {
                const auto* color = tile.packed.data() + index * SurfacePhasePixel::packed_bytes + 6;
                return RGB3(color[0], color[1], color[2]);
            }
        }
    }
    return surface_pixel(column, row).first;
}

void Map::update_night_phase(Map* source)
{
    if (!source || source == this || !is_complete() || !source->water_phase_revision()) return;
    if (!water_phase || water_phase->generation != gen || water_phase->source_generation != source->gen)
    {
        water_phase = std::make_shared<SurfacePhase>();
        water_phase->generation = gen; water_phase->source_generation = source->gen; water_phase->composite = true;
    }
    const auto started = std::chrono::steady_clock::now();
    for (const auto& patch : source->water_phase_patches(water_phase->revision))
    {
        const auto key = SurfacePhase::key(patch.x / SurfacePhase::tile_width, patch.y / SurfacePhase::tile_height);
        auto& tile = water_phase->tiles[key];
        const unsigned long left = (patch.x * image_width + source->image_width - 1) / source->image_width;
        const unsigned long top = (patch.y * image_height + source->image_height - 1) / source->image_height;
        const unsigned long right = ((patch.x + patch.width) * image_width + source->image_width - 1) / source->image_width;
        const unsigned long bottom = ((patch.y + patch.height) * image_height + source->image_height - 1) / source->image_height;
        const bool fresh = tile.packed.empty();
        if (fresh) tile.packed.resize((right - left) * (bottom - top) * 3);
        for (unsigned long y = top; y < bottom; ++y)
            for (unsigned long x = left; x < right; ++x)
            {
                const size_t index = y * image_width + x, local = (y - top) * (right - left) + x - left;
                auto* baseline = tile.packed.data() + local * 3;
                if (fresh)
                {
                    baseline[0] = red_data[index]; baseline[1] = green_data[index]; baseline[2] = blue_data[index];
                }
                const unsigned long sx = x * source->image_width / image_width, sy = y * source->image_height / image_height;
                const RGB3 original = source->original_phase_color(sx, sy), current = source->surface_pixel(sx, sy).first;
                // Apply only the surface reflectance delta, preserving authored city lights.
                red_data[index] = std::clamp(std::lround(baseline[0] + .20 * (int(current.r) - original.r)), 0l, 255l);
                green_data[index] = std::clamp(std::lround(baseline[1] + .25 * (int(current.g) - original.g)), 0l, 255l);
                blue_data[index] = std::clamp(std::lround(baseline[2] + .29 * (int(current.b) - original.b)), 0l, 255l);
            }
        if (tile.rect.revision) water_phase->revisions.erase(tile.rect.revision);
        tile.rect = {left, top, right - left, bottom - top, patch.revision};
        water_phase->revisions[patch.revision] = key;
        water_phase->revision = patch.revision;
        if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(3)) break;
    }
}

void Map::update_water_phase(const LocalClimate& climate, double epoch, double latitude, double longitude,
    double salinity, double pressure, double water_level, double bump_scale, bool ocean_world)
{
    if (!is_complete() || generating_fic_texture || !image_width || !image_height) return;
    if (!water_phase || water_phase->generation != gen)
    {
        water_phase = std::make_shared<SurfacePhase>();
        water_phase->generation = gen;
    }
    auto& state = *water_phase;
    const auto started = std::chrono::steady_clock::now();
    state.sync_epoch(epoch);
    if (state.survey && state.survey->ready.load(std::memory_order_acquire))
    {
        if (state.survey->timeline == state.timeline)
        {
            if (state.catching_up && !state.catchup_surveyed) state.catchup_candidate_start = state.candidate_cursor;
            state.catchup_surveyed = true;
        }
        state.candidates = std::move(state.survey->candidates);
        state.survey.reset();
    }
    if (!state.survey && (state.surveyed.time_since_epoch().count() == 0
        || started - state.surveyed >= std::chrono::seconds(1)))
    {
        auto survey = std::make_shared<SurfacePhaseSurvey>();
        survey->climate = climate; survey->width = image_width; survey->height = image_height;
        survey->lat_scale = lat_scale; survey->lon_scale = lon_scale;
        survey->freezing = seawater_freezing_k(salinity, pressure); survey->epoch = epoch;
        survey->timeline = state.timeline;
        auto job = std::make_shared<SurfacePhaseJob>();
        job->survey = survey;
        job->timeline = state.timeline; job->timeline_token = state.timeline_token;
        if (SurfacePhaseWorker::instance().submit(job))
        {
            state.survey = std::move(survey);
            state.surveyed = started;
        }
    }
    // Keep source snapshots and publication below a short render-thread budget.
    // Many independent jobs can finish between frames instead of waiting for a round trip per pixel patch.
    const unsigned int budget = state.catching_up ? state.catchup_budget_ms : 6;
    for (unsigned int iteration = 0; iteration < state.batch_limit; ++iteration)
    {
        update_water_phase_tile(climate, epoch, latitude, longitude, salinity, pressure, water_level, bump_scale, ocean_world);
        if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(budget)) break;
    }
    if (state.catching_up && state.catchup_surveyed && state.catchup_revisited && !state.catchup_remaining
        && state.candidate_cursor - state.catchup_candidate_start >= state.candidates.size()
        && state.retry_keys.empty() && !state.pending) state.catching_up = false;
}

void Map::update_water_phase_tile(const LocalClimate& climate, double epoch, double latitude, double longitude,
    double salinity, double pressure, double water_level, double bump_scale, bool ocean_world)
{
    if (!is_complete() || generating_fic_texture || !std::isfinite(epoch) || !std::isfinite(latitude)
        || !std::isfinite(longitude) || !image_width || !image_height) return;
    if (!water_phase || water_phase->generation != gen)
    {
        water_phase = std::make_shared<SurfacePhase>();
        water_phase->generation = gen;
    }
    auto& state = *water_phase;
    state.sync_epoch(epoch);
    if (state.pending && (state.pending->timeline != state.timeline || state.pending->ready.load(std::memory_order_acquire)))
    {
        auto job = std::move(state.pending);
        if (!state.queued.empty())
        {
            state.pending = std::move(state.queued.front());
            state.queued.pop_front();
        }
        state.inflight.erase(SurfacePhase::key(job->tile.rect.x / SurfacePhase::tile_width, job->tile.rect.y / SurfacePhase::tile_height));
        if (job->generation != gen || job->timeline != state.timeline)
        {
            if (job->generation == gen && state.retries.size() < state.batch_limit)
            {
                const auto missed = SurfacePhase::key(job->tile.rect.x / SurfacePhase::tile_width,
                    job->tile.rect.y / SurfacePhase::tile_height);
                if (state.retry_keys.insert(missed).second) state.retries.push_back(missed);
            }
            return;
        }
        // Publishing one 16x8 patch is bounded; all thermal work ran on the worker.
        auto tile = std::move(job->tile);
        bool changed = false;
        for (unsigned long y = 0; y < tile.rect.height; ++y)
        {
            for (unsigned long x = 0; x < tile.rect.width; ++x)
            {
                auto& pixel = tile.pixels[y * tile.rect.width + x];
                if (!pixel.eligible) continue;
                const size_t index = (tile.rect.y + y) * image_width + tile.rect.x + x;
                const auto color = pixel.color();
                const auto material = static_cast<SurfaceMaterial>(pixel.surface_material());
                const bool material_changed = pixel.material != static_cast<unsigned char>(material);
                pixel.material = static_cast<unsigned char>(material);
                if (color[0] != red_data[index] || color[1] != green_data[index] || color[2] != blue_data[index] || material_changed)
                {
                    changed = true;
                    red_data[index] = color[0]; green_data[index] = color[1]; blue_data[index] = color[2];
                    if (surface_materials.size() == allocated) surface_materials[index] = material;
                }
            }
        }
        if (changed)
        {
            if (tile.rect.revision) state.revisions.erase(tile.rect.revision);
            tile.rect.revision = ++state.revision;
            state.revisions[tile.rect.revision] = SurfacePhase::key(tile.rect.x / SurfacePhase::tile_width, tile.rect.y / SurfacePhase::tile_height);
            state.recent.push_back(tile.rect);
            if (state.recent.size() > 1024) state.recent.pop_front();
            ++state.published_patches;
            state.published_pixels += tile.pixels.size();
            // Invalidate just the affected 8x8 and 64x64 uniform-region nodes.
            for (int level : {3, 6})
            {
                const unsigned long size = 1ul << level;
                for (unsigned long y = tile.rect.y / size * size; y < tile.rect.y + tile.rect.height; y += size)
                    for (unsigned long x = tile.rect.x / size * size; x < tile.rect.x + tile.rect.width; x += size)
                        uniform_regions.erase((uint64_t(y * image_width + x) << 6) | level);
            }
        }
        tile.last_use = ++state.visits;
        const auto key = SurfacePhase::key(tile.rect.x / SurfacePhase::tile_width, tile.rect.y / SurfacePhase::tile_height);
        const auto previous = state.tiles.find(key);
        if (previous != state.tiles.end() && previous->second.rect.revision
            && previous->second.timeline != state.timeline && state.catchup_remaining) --state.catchup_remaining;
        if (previous != state.tiles.end() && !previous->second.pixels.empty()) state.active.erase(previous->second.lru);
        state.active.push_front(key);
        tile.lru = state.active.begin();
        state.tiles[key] = std::move(tile);
        state.retry_keys.erase(key);
        // Queued jobs can finish together; enforce the active bound at publication too.
        if (state.active.size() > SurfacePhase::tile_limit)
        {
            const auto victim = state.active.back();
            state.active.pop_back();
            auto retired = state.tiles.find(victim);
            if (retired != state.tiles.end())
            {
                if (retired->second.rect.revision) pack_phase_tile(retired->second);
                else state.tiles.erase(retired);
            }
        }
    }
    if (state.inflight.size() >= state.batch_limit) return;
    // One eighth of visits favor the observer; the rest continuously traverse the screened globe.
    const unsigned long columns = (image_width + SurfacePhase::tile_width - 1) / SurfacePhase::tile_width;
    const unsigned long rows = (image_height + SurfacePhase::tile_height - 1) / SurfacePhase::tile_height;
    const uint64_t visit = state.scan++;
    unsigned long tx = 0, ty = 0;
    bool global_candidate = false;
    bool retry_candidate = false;
    while (!state.retries.empty() && !state.retry_keys.count(state.retries.front())) state.retries.pop_front();
    if (visit % 4 == 1 && !state.retries.empty())
    {
        const auto missed = state.retries.front();
        state.retries.pop_front(); state.retry_keys.erase(missed);
        tx = static_cast<uint32_t>(missed); ty = missed >> 32;
        retry_candidate = true;
    }
    else if (visit % 8 == 7 && !state.revisions.empty())
    {
        auto revisit = state.revisions.upper_bound(state.revisit_revision);
        if (revisit == state.revisions.end())
        {
            state.catchup_revisited = true;
            revisit = state.revisions.begin();
        }
        if (revisit->first >= state.catchup_revision) state.catchup_revisited = true;
        state.revisit_revision = revisit->first;
        tx = static_cast<uint32_t>(revisit->second); ty = revisit->second >> 32;
    }
    else if (visit % 8 == 0 || state.candidates.empty())
    {
        const unsigned int focus = idx_of(latitude, longitude);
        if (focus == idx_not_ready || focus >= allocated) return;
        const int offset = static_cast<int>((visit / 8) % 25);
        const long dx = offset == 0 ? 0 : (offset - 1) % 5 - 2, dy = offset == 0 ? 0 : (offset - 1) / 5 - 2;
        tx = (long(focus % image_width / SurfacePhase::tile_width) + dx + columns) % columns;
        ty = std::clamp(long(focus / image_width / SurfacePhase::tile_height) + dy, 0l, long(rows - 1));
    }
    else
    {
        const uint64_t candidate = state.candidates[state.candidate_cursor++ % state.candidates.size()];
        global_candidate = true;
        tx = static_cast<uint32_t>(candidate); ty = candidate >> 32;
    }
    const auto key = SurfacePhase::key(tx, ty);
    // A normal sweep must not place a missed patch at the back of the worker
    // queue before its retry reaches the front, recreating the same starvation.
    if (!retry_candidate && state.retry_keys.count(key)) return;
    if (state.inflight.count(key)) return;
    auto existing = state.tiles.find(key);
    if (existing != state.tiles.end() && existing->second.timeline == state.timeline && std::isfinite(existing->second.epoch)
        && epoch >= existing->second.epoch && epoch - existing->second.epoch < 30) return;
    if ((existing == state.tiles.end() || existing->second.pixels.empty()) && state.active.size() >= SurfacePhase::tile_limit)
    {
        const auto victim = state.active.back();
        state.active.pop_back();
        auto retired = state.tiles.find(victim);
        if (retired != state.tiles.end())
        {
            if (retired->second.rect.revision) pack_phase_tile(retired->second);
            else state.tiles.erase(retired);
        }
    }
    auto job = std::make_shared<SurfacePhaseJob>();
    job->climate = climate; job->epoch = epoch; job->generation = gen;
    job->timeline = state.timeline; job->timeline_token = state.timeline_token;
    job->salinity = salinity; job->pressure = pressure;
    if (existing != state.tiles.end())
    {
        job->tile = existing->second;
        if (job->tile.pixels.empty() && !job->tile.packed.empty())
        {
            job->tile.pixels = unpack_phase_tile(job->tile);
            job->tile.packed.clear();
            for (size_t i = 0; i < job->tile.pixels.size(); ++i)
            {
                auto& pixel = job->tile.pixels[i];
                const unsigned long column = job->tile.rect.x + i % job->tile.rect.width, row = job->tile.rect.y + i / job->tile.rect.width;
                const double lat = half_pi - row / lat_scale, lon = column / lon_scale - _pi;
                pixel.x = -cos(lat) * cos(lon); pixel.y = -cos(lat) * sin(lon); pixel.z = sin(lat);
                pixel.elevation = bump_data ? bump_data[row * image_width + column] : 0;
            }
        }
    }
    else
    {
        auto& tile = job->tile;
        tile.rect = {tx * SurfacePhase::tile_width, ty * SurfacePhase::tile_height,
            std::min(SurfacePhase::tile_width, image_width - tx * SurfacePhase::tile_width),
            std::min(SurfacePhase::tile_height, image_height - ty * SurfacePhase::tile_height), 0};
        tile.pixels.resize(tile.rect.width * tile.rect.height);
        LocalClimate baseline = initial_surface_climate && initial_climate_generation == gen ? *initial_surface_climate : climate;
        if (!initial_surface_climate || initial_climate_generation != gen) baseline.current_conditions = false;
        for (unsigned long y = 0; y < tile.rect.height; ++y)
            for (unsigned long x = 0; x < tile.rect.width; ++x)
            {
                auto& pixel = tile.pixels[y * tile.rect.width + x];
                const unsigned long column = tile.rect.x + x, row = tile.rect.y + y, index = row * image_width + column;
                const double lat = half_pi - row / lat_scale, lon = column / lon_scale - _pi;
                pixel.x = -cos(lat) * cos(lon); pixel.y = -cos(lat) * sin(lon); pixel.z = sin(lat);
                pixel.elevation = bump_data ? bump_data[index] : 0;
                pixel.original = {red_data[index], green_data[index], blue_data[index]};
                pixel.base = pixel.original;
                const auto material = surface_materials.size() == allocated ? surface_materials[index] : SurfaceMaterial::unknown;
                const auto underlying = material == SurfaceMaterial::ice ? SurfaceMaterial::water
                    : material == SurfaceMaterial::frost ? SurfaceMaterial::ground : material;
                pixel.original_material = pixel.material = static_cast<unsigned char>(underlying);
                const double level = procedurally_generated ? bump_scale * (water_level - .5) : 0;
                const bool blue = blue_data[index] > red_data[index] * 1.3 && blue_data[index] > green_data[index] * .8;
                const bool white = std::min({red_data[index], green_data[index], blue_data[index]}) > 155;
                const bool infer_basin = material == SurfaceMaterial::unknown
                    || (procedurally_generated && material == SurfaceMaterial::ground);
                pixel.ocean = material == SurfaceMaterial::water || material == SurfaceMaterial::ice
                    || (infer_basin && (ocean_world
                        || (bump_data && pixel.elevation <= level && water_level > 0 && (procedurally_generated || blue || white))
                        || (!bump_data && blue && water_level > 0)));
                pixel.eligible = pixel.ocean || material == SurfaceMaterial::frost || material == SurfaceMaterial::vegetation
                    || (procedurally_generated && water_level > 0);
                if (!pixel.eligible) continue;
                const double original_ice = procedurally_generated
                    ? local_surface_state(baseline, pixel.x, pixel.y, pixel.z, pixel.elevation, pixel.ocean, salinity, pressure).ice
                    : material == SurfaceMaterial::ice || material == SurfaceMaterial::frost || white ? 1 : 0;
                const double grain = std::clamp((red_data[index] - 192.0) / 63.0, .1, .9);
                pixel.frost = {static_cast<unsigned char>(192 + 63 * grain),
                    static_cast<unsigned char>(224 + 31 * grain), static_cast<unsigned char>(240 + 15 * grain)};
                if (procedurally_generated && pixel.ocean) pixel.frost = procedural_sea_ice_color;
                else if (original_ice > .99 && (white || material == SurfaceMaterial::ice || material == SurfaceMaterial::frost)) pixel.frost = pixel.original;
                if (pixel.ocean && (procedurally_generated || original_ice > .05))
                {
                    const double height = bump_scale > 0 ? std::clamp(pixel.elevation / bump_scale + .5, 0.0, 1.0) : .2;
                    const double depth = std::pow(std::clamp(height / std::max(.001, water_level), 0.0, 1.0), 3);
                    pixel.base = {static_cast<unsigned char>(12 + 16 * depth),
                        static_cast<unsigned char>(24 + (ocean_world ? 24 : 168) * depth),
                        static_cast<unsigned char>((ocean_world ? 32 : 192) + (ocean_world ? 128 : 32) * depth)};
                }
                else if (procedurally_generated && white && material == SurfaceMaterial::vegetation && mcel
                    && (mcel->typeclass() == class_planet || mcel->typeclass() == class_moon))
                {
                    const auto* planet = static_cast<Planet*>(mcel);
                    const double shade = white ? grain : 1;
                    pixel.base = {static_cast<unsigned char>(planet->vegetation_r * shade),
                        static_cast<unsigned char>(planet->vegetation_g * shade), static_cast<unsigned char>(planet->vegetation_b * shade)};
                }
                else if (!pixel.ocean && original_ice > .05)
                    pixel.base = {static_cast<unsigned char>(80 + 40 * grain),
                        static_cast<unsigned char>(65 + 35 * grain), static_cast<unsigned char>(55 + 30 * grain)};
                pixel.ice = original_ice;
            }
    }
    if (job->tile.timeline != state.timeline) job->tile.epoch = NAN;
    job->tile.timeline = state.timeline;
    if (SurfacePhaseWorker::instance().submit(job))
    {
        state.inflight.insert(key);
        if (state.pending) state.queued.push_back(std::move(job));
        else state.pending = std::move(job);
    }
    else if (global_candidate) --state.candidate_cursor;
    else if (retry_candidate && state.retry_keys.insert(key).second) state.retries.push_back(key);
}

json Map::water_phase_to_json() const
{
    if (!water_phase || water_phase->generation != gen) return nullptr;
    json tiles = json::array();
    for (const auto& item : water_phase->tiles)
    {
        const auto& tile = item.second;
        json pixels = json::array();
        const auto decoded = tile.pixels.empty() ? unpack_phase_tile(tile) : std::vector<SurfacePhasePixel>();
        const auto& saved_pixels = tile.pixels.empty() ? decoded : tile.pixels;
        for (const auto& pixel : saved_pixels)
            pixels.push_back({pixel.base[0], pixel.base[1], pixel.base[2], pixel.frost[0], pixel.frost[1], pixel.frost[2],
                pixel.original[0], pixel.original[1], pixel.original[2], pixel.original_material,
                (pixel.eligible ? 1 : 0) | (pixel.ocean ? 2 : 0) | (pixel.frozen_surface ? 4 : 0) | (pixel.active ? 8 : 0) | (pixel.evaporated ? 16 : 0), pixel.ice,
                std::isfinite(pixel.energy) ? json(pixel.energy) : json(nullptr),
                std::isfinite(pixel.temperature) ? json(pixel.temperature) : json(nullptr)});
        tiles.push_back({{"x", tile.rect.x}, {"y", tile.rect.y}, {"width", tile.rect.width}, {"height", tile.rect.height},
            {"epoch", tile.epoch}, {"thermal_current", tile.timeline == water_phase->timeline && std::isfinite(tile.epoch)}, {"pixels", std::move(pixels)}});
    }
    return {{"schema", 3}, {"ice_model", IceSeason::checkpoint_model},
        {"width", image_width}, {"height", image_height}, {"tiles", std::move(tiles)}};
}

void Map::water_phase_from_json(const json& saved)
{
    if (!is_complete() || !saved.is_object() || (saved.value("schema", 0) != 1 && saved.value("schema", 0) != 2 && saved.value("schema", 0) != 3)
        || saved.value("width", 0ul) != image_width || saved.value("height", 0ul) != image_height
        || !saved.contains("tiles") || !saved["tiles"].is_array()) return;
    const uint64_t previous_revision = water_phase && water_phase->generation == gen ? water_phase->revision : 0;
    water_phase = std::make_shared<SurfacePhase>();
    water_phase->generation = gen;
    water_phase->revision = previous_revision;
    uniform_regions.clear();
    const bool current_energy_model = saved.contains("ice_model") && saved["ice_model"] == IceSeason::checkpoint_model;
    for (const auto& entry : saved["tiles"])
    {
        SurfacePhaseTile tile;
        tile.rect = {entry.value("x", image_width), entry.value("y", image_height), entry.value("width", 0ul), entry.value("height", 0ul), 0};
        if (!tile.rect.width || !tile.rect.height || tile.rect.width > SurfacePhase::tile_width || tile.rect.height > SurfacePhase::tile_height
            || tile.rect.x >= image_width || tile.rect.y >= image_height || tile.rect.width > image_width - tile.rect.x
            || tile.rect.height > image_height - tile.rect.y || !entry.contains("pixels") || !entry["pixels"].is_array()
            || tile.rect.x % SurfacePhase::tile_width || tile.rect.y % SurfacePhase::tile_height
            || entry["pixels"].size() != tile.rect.width * tile.rect.height) continue;
        if (water_phase->tiles.count(SurfacePhase::key(tile.rect.x / SurfacePhase::tile_width, tile.rect.y / SurfacePhase::tile_height))) continue;
        tile.epoch = ocean_numeric(entry, "epoch");
        if (!entry.value("thermal_current", true)) tile.epoch = NAN;
        bool valid = true;
        json values = entry["pixels"];
        normalize_uncertain_numbers(values);
        for (const auto& value : values)
        {
            if (!value.is_array() || (value.size() != 12 && value.size() != 13 && value.size() != 14)) { valid = false; break; }
            for (size_t index = 0; index < 12; ++index) if (!value[index].is_number()) valid = false;
            if (value.size() >= 13 && !value[12].is_null()
                && (!value[12].is_number() || !std::isfinite(value[12].get<double>()))) valid = false;
            if (value.size() == 14 && !value[13].is_null()
                && (!value[13].is_number() || !std::isfinite(value[13].get<double>()))) valid = false;
            if (!valid) break;
            for (int channel = 0; channel < 9; ++channel)
                if (value[channel].get<double>() < 0 || value[channel].get<double>() > 255) valid = false;
            if (value[9].get<double>() < 0 || value[9].get<double>() > 5
                || value[10].get<double>() < 0 || value[10].get<double>() > 31
                || !std::isfinite(value[11].get<double>()) || value[11].get<double>() < 0 || value[11].get<double>() > 1) valid = false;
        }
        if (!valid) continue;
        for (size_t i = 0; i < values.size(); ++i)
        {
            const auto& value = values[i];
            SurfacePhasePixel pixel;
            for (int channel = 0; channel < 3; ++channel)
            {
                pixel.base[channel] = value[channel].get<unsigned char>();
                pixel.frost[channel] = value[channel + 3].get<unsigned char>();
                pixel.original[channel] = value[channel + 6].get<unsigned char>();
            }
            pixel.original_material = value[9].get<unsigned char>();
            pixel.material = pixel.original_material;
            const int flags = value[10];
            pixel.eligible = flags & 1; pixel.ocean = flags & 2;
            pixel.frozen_surface = flags & 4;
            pixel.active = saved.value("schema", 0) < 3 || (flags & 8);
            pixel.evaporated = flags & 16;
            pixel.ice = std::clamp(value[11].get<float>(), 0.0f, 1.0f);
            if (value.size() >= 13 && value[12].is_number()) pixel.energy = value[12].get<double>();
            if (value.size() == 14 && value[13].is_number()) pixel.temperature = value[13].get<float>();
            // Keep the stored energy, but reconstruct its current-date replacement
            // before publication if it came from the superseded ice calculation.
            if (std::isfinite(pixel.energy) && !current_energy_model)
                tile.epoch = NAN;
            const unsigned long column = tile.rect.x + i % tile.rect.width, row = tile.rect.y + i / tile.rect.width;
            const double lat = half_pi - row / lat_scale, lon = column / lon_scale - _pi;
            pixel.x = -cos(lat) * cos(lon); pixel.y = -cos(lat) * sin(lon); pixel.z = sin(lat);
            pixel.elevation = bump_data ? bump_data[row * image_width + column] : 0;
            tile.pixels.push_back(pixel);
        }
        tile.rect.revision = ++water_phase->revision;
        const auto key = SurfacePhase::key(tile.rect.x / SurfacePhase::tile_width, tile.rect.y / SurfacePhase::tile_height);
        water_phase->revisions[tile.rect.revision] = key;
        water_phase->recent.push_back(tile.rect);
        // Publish colors, materials and temperatures together, including a restored snapshot.
        for (size_t i = 0; i < tile.pixels.size(); ++i)
        {
            auto& pixel = tile.pixels[i];
            if (!pixel.eligible) continue;
            const auto index = (tile.rect.y + i / tile.rect.width) * image_width + tile.rect.x + i % tile.rect.width;
            const auto color = pixel.color();
            red_data[index] = color[0]; green_data[index] = color[1]; blue_data[index] = color[2];
            pixel.material = pixel.surface_material();
            if (surface_materials.size() == allocated) surface_materials[index] = static_cast<SurfaceMaterial>(pixel.material);
        }
        if (water_phase->active.size() >= SurfacePhase::tile_limit) pack_phase_tile(tile);
        else
        {
            water_phase->active.push_front(key);
            tile.lru = water_phase->active.begin();
        }
        water_phase->tiles[key] = std::move(tile);
    }
}

std::pair<RGB3, SurfaceMaterial> Map::surface_pixel(unsigned long column, unsigned long row) const
{
    const auto index = row * image_width + column;
    if (!is_complete() || column >= image_width || row >= image_height || index >= allocated)
        return {RGB3(0, 8, 24), SurfaceMaterial::unknown};
    return {RGB3(red_data[index], green_data[index], blue_data[index]),
        phase_material(column, row, surface_materials.size() == allocated ? surface_materials[index] : SurfaceMaterial::unknown)};
}

std::array<double, 4> Map::surface_pixel_bounds(unsigned long column, unsigned long row) const
{
    if (!(lat_scale > 0) || !(lon_scale > 0)) return {0, 0, 0, 0};
    // idx_of uses floor for longitude and ceil for latitude; the polar rows are clipped.
    const double north = row == 0 ? half_pi : std::clamp(half_pi - (row - 1) / lat_scale, -half_pi, half_pi);
    const double south = row + 1 >= image_height ? -half_pi : std::clamp(half_pi - row / lat_scale, -half_pi, half_pi);
    const double west = column == 0 ? -_pi : std::clamp(column / lon_scale - _pi, -_pi, _pi);
    const double east = column + 1 >= image_width ? _pi : std::clamp((column + 1) / lon_scale - _pi, -_pi, _pi);
    return {south, north, west, east};
}

SurfaceMaterial Map::material_at(double latitude, double longitude)
{
    if (generating_fic_texture || !is_complete()
        || !std::isfinite(latitude) || !std::isfinite(longitude)) return SurfaceMaterial::unknown;
    const unsigned int index = idx_of(latitude, longitude);
    if (index == idx_not_ready || index >= allocated) return SurfaceMaterial::unknown;
    return phase_material(index % image_width, index / image_width,
        surface_materials.size() == allocated ? surface_materials[index] : SurfaceMaterial::unknown);
}

RGB3 Map::color_at(double lat, double lon)
{
    RGB3 result;
    if (generating_fic_texture && (!has_rgb_data() || !allocated))
    {
        result.r = result.g = result.b = 255;
    }
    else
    {
        unsigned int idx = idx_of(lat, lon);
        if (idx == idx_not_ready || !allocated)
        {
            result.r = result.g = result.b = 255;
            return result;
        }
        if (idx >= allocated)
        {
            idx = allocated - 1;
        }
        result.r = red_data   ? red_data[idx]   : 255;
        result.g = green_data ? green_data[idx] : 255;
        result.b = blue_data  ? blue_data[idx]  : 255;
    }
    return result;
}

std::pair<RGB3, SurfaceMaterial> Map::surface_at(double latitude, double longitude)
{
    RGB3 color(255, 255, 255);
    if (generating_fic_texture && (!has_rgb_data() || !allocated))
        return {color, SurfaceMaterial::unknown};
    const unsigned int index = idx_of(latitude, longitude);
    if (index == idx_not_ready || !allocated) return {color, SurfaceMaterial::unknown};
    const unsigned long color_index = std::min<unsigned long>(index, allocated - 1);
    color = RGB3(red_data ? red_data[color_index] : 255,
        green_data ? green_data[color_index] : 255, blue_data ? blue_data[color_index] : 255);
    SurfaceMaterial material = SurfaceMaterial::unknown;
    if (!generating_fic_texture && is_complete() && surface_materials.size() == allocated
        && std::isfinite(latitude) && std::isfinite(longitude) && index < surface_materials.size())
        material = surface_materials[index];
    return {color, phase_material(color_index % image_width, color_index / image_width, material)};
}

RGB3 Map::color_at_bilinear(double lat, double lon) const
{
    if (!is_complete() || !image_width || allocated < image_width * image_height
        || !std::isfinite(lat) || !std::isfinite(lon))
    {
        return RGB3(0, 0, 0);
    }

    // Use the same angular grid as color_at(), interpolating across the longitude seam.
    double wrapped_lon = fmod(lon + _pi, 2.0 * _pi);
    if (wrapped_lon < 0)
    {
        wrapped_lon += 2.0 * _pi;
    }
    const double xf = wrapped_lon * lon_scale;
    const double yf = std::clamp((half_pi - lat) * lat_scale, 0.0, (double)(image_height - 1));
    const double x_floor = floor(xf);
    const unsigned long x0 = (unsigned long)x_floor % image_width;
    const unsigned long x1 = (x0 + 1) % image_width;
    const unsigned long y0 = (unsigned long)floor(yf);
    const unsigned long y1 = std::min(y0 + 1, image_height - 1);
    const double tx = xf - x_floor;
    const double ty = yf - y0;

    auto channel = [&](const unsigned char *data) -> unsigned char
    {
        const double top = data[y0 * image_width + x0] * (1.0 - tx) + data[y0 * image_width + x1] * tx;
        const double bottom = data[y1 * image_width + x0] * (1.0 - tx) + data[y1 * image_width + x1] * tx;
        return (unsigned char)std::clamp(top * (1.0 - ty) + bottom * ty + 0.5, 0.0, 255.0);
    };
    return RGB3(channel(red_data), channel(green_data), channel(blue_data));
}

double Map::elevation_at_bilinear(double lat, double lon) const
{
    if (!calibrated_bump.empty()) return calibrated_bump.sample(lat, lon);
    if (!bump_data || !image_width || !image_height || allocated < image_width * image_height
        || !std::isfinite(lat) || !std::isfinite(lon))
    {
        return 0.0;
    }
    double wrapped_lon = fmod(lon + _pi, 2.0 * _pi);
    if (wrapped_lon < 0.0)
    {
        wrapped_lon += 2.0 * _pi;
    }
    const double xf = wrapped_lon * lon_scale;
    const double yf = std::clamp((half_pi - lat) * lat_scale, 0.0, (double)(image_height - 1));
    const double x_floor = floor(xf);
    const unsigned long x0 = (unsigned long)x_floor % image_width;
    const unsigned long x1 = (x0 + 1) % image_width;
    const unsigned long y0 = (unsigned long)floor(yf);
    const unsigned long y1 = std::min(y0 + 1, image_height - 1);
    const double tx = xf - x_floor, ty = yf - y0;
    auto sample = [&](unsigned long x, unsigned long y) -> double
    {
        const double height = bump_data[y * image_width + x];
        return std::isfinite(height) ? height : 0.0;
    };
    const double top = sample(x0, y0) * (1.0 - tx) + sample(x1, y0) * tx;
    const double bottom = sample(x0, y1) * (1.0 - tx) + sample(x1, y1) * tx;
    return top * (1.0 - ty) + bottom * ty;
}

double Map::elevation_at(double lat, double lon)
{
    if (!calibrated_bump.empty()) return calibrated_bump.sample(lat, lon);
    if (bump_data)
    {
        unsigned int idx = idx_of(lat, lon);
        if (idx >= allocated) return 0;
        return (isnan(bump_data[idx]) || isinf(bump_data[idx])) ? 0 : bump_data[idx];
    }
    else return 0.0;
}

double CelestialObject::estimate_surface_gravity()
{
    return (mass / earth_mass) / pow(volumetric_mean_radius / earth_radius, 2);
}

// TODO: Make this also work with Moon class width/depth somehow.
double CelestialObject::get_equatorial_radius()
{
    if (typeclass() == class_star &&
        (!(volumetric_mean_radius > 0) || !std::isfinite(volumetric_mean_radius)) &&
        stellar_regime(this) == regime_degenerate)
    {
        static_cast<Star*>(this)->estimate_radius();
    }
    double polar_ratio = 1.0 - effective_oblateness();
    if (!(polar_ratio > 0)) return volumetric_mean_radius;
    return volumetric_mean_radius / pow(polar_ratio, 1.0/3.0);
}

void alienorum::Atmosphere::calculate_tau(double pressure)
{
    if (!comp) return;                      // void function: nothing to return but control
    tau = atmospheric_tau(pressure*0.000009869,
        comp->CO2_portion, comp->CH4_portion, comp->H2O_portion, comp->N2O_portion,
        comp->O3_portion,  comp->SO2_portion, comp->H2S_portion, comp->CO_portion,
        comp->HCN_portion, comp->H2_portion,  comp->NH3_portion, comp->C2H6_portion);
}

// Sum reflected light in the renderer's linear color domain, before view settings.
// Equirectangular rows represent unequal areas; polar pixels receive less weight.
Color Map::mean_texture_color(CelestialObject* body) const
{
    Color result(0, 0, 0);
    if (!has_rgb_data()) return result;
    LocalClimate climate;
    // Photometry must not estimate temperature, albedo, water, or atmosphere.
    climate.stellar_locked = body && body->orbit && body->orbit->center
        && body->orbit->center->typeclass() == class_star && body->is_tidal_locked();
    if (climate.stellar_locked)
    {
        CelestialObject* source = body->get_light_center();
        const double angle = body->local_solar_time(0);
        if (source && angle >= 0)
        {
            const double longitude = _pi - angle;
            const double latitude = source->Decl_as_radians(body->location);
            climate.sun_x = -cos(latitude) * cos(longitude);
            climate.sun_y = -cos(latitude) * sin(longitude);
            climate.sun_z = sin(latitude);
        }
    }
    double total = 0;
    for (unsigned long y = 0; y < image_height; ++y)
    {
        const double theta = _pi * (y + .5) / image_height;
        const double weight = sin(theta);
        for (unsigned long x = 0; x < image_width; ++x)
        {
            const double phi = 2 * _pi * (x + .5) / image_width;
            if (climate.stellar_locked && sin(theta) * (cos(phi) * climate.sun_x
                + sin(phi) * climate.sun_y) + cos(theta) * climate.sun_z <= 0) continue;
            const unsigned long index = y * image_width + x;
            result.red += weight * pow(red_data[index] / 255.0, default_gamma);
            result.green += weight * pow(green_data[index] / 255.0, default_gamma);
            result.blue += weight * pow(blue_data[index] / 255.0, default_gamma);
            total += weight;
        }
    }
    if (total > 0)
    {
        result.red /= total;
        result.green /= total;
        result.blue /= total;
    }
    return result;
}

double Map::texture_bv(CelestialObject* body) const
{
    const Color mean = mean_texture_color(body);
    if (!(mean.blue > 0 && mean.green > 0)) return NAN;
    return log(mean.green / mean.blue) * invlogmagnbase - bv_correction;
}

bool Map::texture_color_exempt(const Planet* body) const
{
    if (body && body->has_sim_life.value_or(false)) return true;
    double wet = 0, total = 0;
    for (unsigned long y = 0; y < image_height; ++y)
    {
        const double weight = sin(_pi * (y + .5) / image_height);
        for (unsigned long x = 0; x < image_width; ++x)
        {
            const unsigned long index = y * image_width + x;
            const auto material = index < surface_materials.size() ? surface_materials[index] : SurfaceMaterial::unknown;
            total += weight;
            if (material == SurfaceMaterial::vegetation) return true;
            if (material == SurfaceMaterial::water || material == SurfaceMaterial::ice || material == SurfaceMaterial::frost)
                wet += weight;
        }
    }
    return total > 0 && wet / total >= .2 - 1e-12;
}

void Map::calibrate_texture_bv(CelestialObject* body, double target)
{
    // Only modest pigment adjustments are allowed. Fixed ice, oceans, vegetation,
    // and a physically implausible input color retain their natural palettes.
    if (texture_color_exempt(static_cast<Planet*>(body))) return;
    const double measured = texture_bv(body);
    if (!std::isfinite(measured) || !std::isfinite(target) || fabs(target - measured) > .4) return;
    const double factor = pow(magnbase, (measured - target) / default_gamma);
    // Carry fractional bytes between pixels so repeated regeneration does not
    // accumulate a one-byte channel bias, especially on nearly uniform skies.
    double residual = 0;
    for (unsigned long i = 0; i < allocated; ++i)
    {
        const double value = std::clamp(blue_data[i] * factor, 0.0, 255.0);
        const double rounded = std::clamp(std::round(value + residual), 0.0, 255.0);
        residual += value - rounded;
        blue_data[i] = static_cast<unsigned char>(rounded);
    }
}

namespace
{
    double tidal_volcanic_activity(const Planet& planet)
    {
        const double flux = planet.tidal_heat_flux();
        const double radius = planet.volumetric_mean_radius;
        // This display threshold selects prominent silicate volcanism from tidal heat alone.
        if (planet.type == icy || !std::isfinite(flux) || flux < .2
            || !std::isfinite(radius) || radius <= 0) return 0;
        return std::min(1.0, std::log1p(flux) / std::log1p(10.0));
    }

    double volcanic_resurfacing(double activity)
    {
        return TerrainContours::smooth(.10, .78, activity);
    }

}

void Map::paint_volcanic_surface(const std::vector<volcanism::Vent>& vents, double radius_m, double flux)
{
    lava_emission.reset();
    active_caldera_floor.clear();
    if (vents.empty()) return;
    active_caldera_floor.resize(allocated);
    using namespace volcanism;
    const double pixel = _pi / image_height;
    const auto visit = [&](Point center, double arc, const auto& paint)
    {
        visit_cap(center, arc, image_width, image_height, [&](size_t i, Point p)
        {
            if (surface_materials[i] == SurfaceMaterial::ground || surface_materials[i] == SurfaceMaterial::vegetation)
                paint(i, p);
        });
    };
    const auto deposit = [&](size_t i, double opacity, double r, double g, double b)
    {
        red_data[i] += (r - red_data[i]) * opacity;
        green_data[i] += (g - green_data[i]) * opacity;
        blue_data[i] += (b - blue_data[i]) * opacity;
        if (opacity > .5) surface_materials[i] = SurfaceMaterial::ground;
    };
    const auto elevation = [&](Point p)
    {
        return elevation_at_bilinear(std::asin(std::clamp(p.z, -1.0, 1.0)), std::atan2(p.y, p.x) - _pi);
    };
    // Old surfaces are painted first. Successive eruptions bury earlier flow margins.
    std::vector<Vent> history(vents);
    std::stable_sort(history.begin(), history.end(), [](const Vent& a, const Vent& b) { return a.age > b.age; });
    const int rows = static_cast<int>(std::min(image_height, 384ul)), cols = 2 * rows;
    const auto floods = flood_provinces(history, rows, radius_m, flux, elevation, [&](Point p)
    {
        return fBm(23*p.x + vents.front().twist, 23*p.y + 19, 23*p.z + 41, 4, 2, .56);
    });
    for (size_t y = 0; y < image_height; ++y)
    {
        const double fy = std::clamp(double(y) * rows / image_height - .5, 0., double(rows-1));
        const int y0 = int(fy), y1 = std::min(rows-1, y0+1);
        for (size_t x = 0; x < image_width; ++x)
        {
            const size_t i = y * image_width + x;
            if (surface_materials[i] != SurfaceMaterial::ground) continue;
            const double fx = double(x) * cols / image_width - .5;
            const int left = int(std::floor(fx)), x0 = (left + cols) % cols, x1 = (x0 + 1) % cols;
            const double tx = fx - left, ty = fy - y0;
            double opacity = 0, r = 0, g = 0, b = 0;
            const auto add = [&](const FloodCell& cell, double weight)
            {
                const double cover = weight * cell.opacity;
                opacity += cover;
                r += cover * (cell.light + cell.red);
                g += cover * cell.light;
                b += cover * (cell.light + cell.blue);
            };
            add(floods[y0*cols+x0], (1-tx)*(1-ty));
            add(floods[y0*cols+x1], tx*(1-ty));
            add(floods[y1*cols+x0], (1-tx)*ty);
            add(floods[y1*cols+x1], tx*ty);
            if (opacity > 0)
            {
                const double grain = .20 * (green_data[i] - 84);
                deposit(i, opacity, r/opacity + grain, g/opacity + grain, b/opacity + grain);
            }
        }
    }
    double weights = 0;
    for (const Vent& vent : history)
    {
        weights += vent.hot_weight;
        route_flows(vent, radius_m, elevation, [&](Point start, Point end, double width, double ceiling, int branch)
        {
            const Point segment = end - start;
            const double length2 = dot(segment, segment);
            const double shade = 28 + 50 * vent.age + 8 * std::sin(vent.twist + branch);
            visit(start, width * 1.35 + 1.01 * std::sqrt(length2), [&](size_t i, Point p)
            {
                const Point delta = p - start;
                const double t = std::clamp(dot(delta, segment) / length2, 0.0, 1.0);
                const Point offset = delta - segment * t;
                const double ragged = fBm(165*p.x + vent.twist, 165*p.y, 165*p.z, 3, 2.1, .5);
                const double r = std::sqrt(dot(offset, offset)) / (width * (.62 + .67 * ragged));
                if (r >= 1 || bump_data[i] > ceiling) return;
                const double opacity = (1 - TerrainContours::smooth(.65 - .35 * vent.age, 1, r)) * (.82 - .30 * vent.age);
                const double stone = shade + 18 * (ragged - .5);
                deposit(i, opacity, stone + 3, stone, stone - 4);
            });
        });
        const double reach = std::max(1.3 * vent.radius, 1.35 * vent.fallout);
        visit(vent.frame.center, reach, [&](size_t i, Point p)
        {
            const auto land = profile(vent, p);
            if (vent.fallout > 0)
            {
                const double radial = (p - vent.frame.center).magnitude() / vent.fallout;
                const double edge = .83 + .16 * std::cos(land.angle - vent.twist) + .06 * std::sin(3 * land.angle);
                const double ash = (1 - TerrainContours::smooth(.02, .35, std::abs(radial - edge)))
                    * (.3 + .5 * (1 - vent.age));
                if (vent.so2_frost) deposit(i, ash, 209, 204, 186);
                else deposit(i, ash, 134, 120, 99);
            }
            if (land.r >= 1) return;
            const double flank = 1 - TerrainContours::smooth(.20, 1, land.r);
            const double stone = 49 + vent.age * 36 + 13 * std::cos(land.angle + land.r * 4 + vent.twist);
            deposit(i, flank * .84, stone + 4, stone + 2, stone - 4);
            // A collapsed, mostly crusted floor can have a dark terrace or a remnant island.
            const double terrace = 1 - TerrainContours::smooth(.36, .75, land.r / vent.pit);
            const double island = terrace * TerrainContours::smooth(.35, .85, vent.age);
            const double floor = 21 + 27 * vent.age + 51 * island;
            deposit(i, land.floor, floor + 3, floor + 1, floor);
            if (land.floor > .5) active_caldera_floor[i] = vent.hot_weight > 0;
        });
    }
    if (weights == 0) return;

    auto emission = std::make_unique<Map>();
    emission->image_width = image_width;
    emission->image_height = image_height;
    emission->allocated = allocated;
    emission->lon_scale = lon_scale;
    emission->lat_scale = lat_scale;
    emission->inv_lon_scale = inv_lon_scale;
    emission->inv_lat_scale = inv_lat_scale;
    emission->red_data = new unsigned char[allocated]();
    emission->green_data = new unsigned char[allocated]();
    emission->blue_data = new unsigned char[allocated]();

    // Allocate 10% of tidal power to freshly exposed 1450 K silicate melt.
    // The rest can leave through cooler crust or diffuse heat flow. Represent
    // unresolved openings by a normalized area filter, then apply display exposure.
    constexpr double melt_flux = .95 * STEFAN_BOLTZMANN * 1450.*1450.*1450.*1450.;
    const double exposed_area = 4 * _pi * std::min(.002, .10 * flux / melt_flux);
    for (const Vent& vent : vents)
    {
        if (vent.hot_weight == 0) continue;
        const double area = exposed_area * vent.hot_weight / weights;
        // A few openings along one margin of a crusted lake, at different temperatures
        // from the cold interior. Subpixel widths aggregate their emitting area.
        for (int opening = 0; opening < 3; ++opening)
        {
            const double angle = vent.twist + opening * .80;
            const double u = std::cos(angle), v = vent.aspect * std::sin(angle);
            const Point source = vent.frame.offset(vent.orientation + std::atan2(v,u),
                .73 * vent.pit * vent.radius * std::hypot(u,v));
            const Frame local(source);
            const double core2 = area / (6 * _pi);
            const double sx2 = core2 + pixel * pixel * (1 - source.z * source.z) / 12;
            const double sy2 = core2 + pixel * pixel / 12;
            const double peak = core2 / std::sqrt(sx2 * sy2);
            visit(source, 4 * std::sqrt(sy2), [&](size_t i, Point p)
            {
                const double x = dot(p, local.east), y = dot(p, local.north);
                const double fraction = peak * std::exp(-.5 * (x*x / sx2 + y*y / sy2));
                const double prior = emission->red_data[i] / 245.;
                const double glow = 1 - (1 - prior) * std::exp(-72 * fraction);
                emission->red_data[i] = static_cast<unsigned char>(std::lround(245 * glow));
                emission->green_data[i] = static_cast<unsigned char>(std::lround(102 * glow));
                emission->blue_data[i] = static_cast<unsigned char>(std::lround(31 * glow));
            });
        }
    }
    for (size_t i = 0; i < allocated; ++i)
    {
        if (emission->red_data[i]) deposit(i, emission->red_data[i] / 245., 245, 102, 31);
    }
    emission->touch_gen();
    emission->procedurally_generated = true;
    lava_emission = std::move(emission);
}

void Map::generate_rocky_map(CelestialObject *cel)
{
    // Physical color calibration is fixed for this texture, independent of the view.
    const double color_correction = bv_correction;
    if (render_saved_planet(cel, [this](CelestialObject* working) { generate_rocky_map(working); })) return;
    const double input_bv = cel->BV_color;
    Planet *p = (Planet*)cel;
    const bool fresh_ultramafic = p->surface_geology.is_object()
        && p->surface_geology.value("model", json()) == "fresh_ultramafic_volcanic_plains";
    const double volcanic_activity = tidal_volcanic_activity(*p);
    const double resurfacing = volcanic_resurfacing(volcanic_activity);
    bool want_overcast_sky = p->preserve_loaded_parameters && p->overcast;
    assert(cel->typeclass() == class_planet || cel->typeclass() == class_moon);
    std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
    bool create_bump;
    double bump_scale, inv_bump_scale;
    std::unique_lock<std::mutex> lock(mtx);
    try
    {
        cel->randomize();
        generating_fic_texture = true;

        int lr = cel->fictitious_map_height;
        double BV = cel->BV_color;
        if (BV < 0.8) BV = 0.8;                 // most rocks aren't blue
        bool force_has_water = false;
        if (!p->preserve_loaded_parameters && !p->has_water_supplied && (cel->type == waterworld || cel->type == hycean))
        {
            p->has_water = 1;
            force_has_water = true;
        }

        if (!p->preserve_loaded_parameters) p->temperature = 0;
        double T_surf = p->estimate_surface_temperature();
        double pressure = p->get_surface_pressure();

        p->estimate_habitability();
        const bool water_constrained = p->has_water_supplied || p->surface_water_model.is_object();
        pressure = p->get_surface_pressure();
        T_surf = p->estimate_surface_temperature();
        // Use the same pressure correction as water cloud generation.
        const double inverse_boil = 1.0 / (water_freezing + 100.0)
            - (8.314 / 40660.0) * std::log(std::max(1.0, pressure) / 1.0e5);
        const double Tboil = inverse_boil > 0 ? std::min(647.096, 1.0 / inverse_boil) : 647.096;

        if (!p->preserve_loaded_parameters && !water_constrained && !force_has_water && pressure >= 5*oneatm && T_surf >= 400)
        {
            p->has_water = 0;
            const CloudClimate clouds = CloudClimate::prepare(*p);
            const CloudLayer equator = clouds.valid ? clouds.at(1, 0, 0) : CloudLayer();
            want_overcast_sky = p->cloud_map == nullptr && equator.coverage >= 0.9 && equator.optical_depth >= 5;
            if (want_overcast_sky)
            {
                p->transparent_clouds = false;
                p->overcast = true;
            }
        }
        else if (!p->preserve_loaded_parameters && !water_constrained && !force_has_water && pressure < 150)
        {
            p->has_water = 0;
        }

        int octaves = 5 + (cel->cel_rand() % 4);
        double lacbase = sqrt(fmax(1, log(cel->volumetric_mean_radius)));
        double lacunarity = p->cel_frand(0.51*lacbase, 0.53*lacbase);
        double gain = p->has_water ? 0.5 : 2.5;
        double scale = p->cel_frand(p->has_water ? 1.5 : 0.2, p->has_water ? 2.9 : 0.8);             // Controls feature sizes (smaller scale = larger continents)

        Color col = Color::color_from_magnitude_indices(0, BV, BV, default_brightness, color_correction);
        RGB3 rgb = Color::rgb_from_color(col, -1, 1.0 / default_gamma, false);

        // Tholins only survive on cold, distant bodies (Pluto, Triton, the icy moons), staining an
        // otherwise pale crust. Elsewhere provinces stay a neutral tint of the base rock color.
        bool cold_icy_world = (cel->type == icy) && (T_surf < 150.0);
        if (cold_icy_world)
        {
            rgb.r = (unsigned char)(rgb.r * 0.15 + 235 * 0.85);
            rgb.g = (unsigned char)(rgb.g * 0.15 + 235 * 0.85);
            rgb.b = (unsigned char)(rgb.b * 0.15 + 240 * 0.85);
        }

        int radd = (int)(0.15*rgb.r), gadd = (int)(0.15*rgb.g), badd = (int)(0.15*rgb.b);

        create_bump = (bump_data == nullptr);
        if (create_bump)
        {
            image_height = lr;
            image_width = image_height * 2;
            allocated = image_height * image_width;
            bump_data = new double[allocated];
            memset(bump_data, 0, allocated*sizeof(double));
        }
        else
        {
            lr = cel->fictitious_map_height = image_height;
        }

        allocated = image_height * image_width;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];

        // Keep generated biome identity independent of its visible pigment color.
        surface_materials.assign(allocated, cold_icy_world ? SurfaceMaterial::ice : SurfaceMaterial::ground);

        lat_scale = (double)image_height / _pi;
        lon_scale = (double)image_width / (_pi * 2);
        inv_lat_scale = 1.0 / lat_scale;
        inv_lon_scale = 1.0 / lon_scale;
        bump_scale = p->m_bump_scale = p->estimate_bump_scale();
        inv_bump_scale = 1.0 / bump_scale;
        const double radius_m = p->volumetric_mean_radius;
        const double gravity = radius_m > 0 ? 9.80665 * (p->mass / earth_mass) * std::pow(earth_radius / radius_m, 2) : 0;
        auto volcanoes = volcanism::make_vents(p->rnd_seed, radius_m, gravity > 0 ? gravity : 9.80665,
            volcanic_activity, pressure);
        if (create_bump)
        {
            for (const auto& vent : volcanoes)
                volcanism::visit_cap(vent.frame.center, 1.3 * vent.radius, image_width, image_height, [&](size_t i, Point point)
                {
                    bump_data[i] = std::max(bump_data[i], volcanism::profile(vent, point).relief);
                });
        }
        std::cout << "Allocated " << allocated << " pixels for fictitious rocky " << cel->name << " map." << std::endl;

        double inv_h2o_level = 0, phi, theta, u, v, nx, ny, nz, height_value, r_weight, T_local, sh;
        
        // Lower multiplier creates massive, continental-scale province shifts
        double province_scale = scale * 0.15; 
        double warp_scale = scale * 0.5;     
        double warp_strength = 0.8;          
        double albedo_value, grain_value, border_noise;

        double province_pos, province_t, rmult, gmult, bmult;
        double edge_dist, mottle_strength, mottle_noise, hue_noise;
        unsigned int x, y;
        unsigned long idx;
        int province_idx, neighbor_province_idx;
        const LocalClimate annual_climate = p->local_climate();
        const double salinity = p->ocean_chemistry().at("salinity_g_kg").get<double>();
        const double freezing = seawater_freezing_k(salinity, pressure);
        bool liquid_water = false;
        if (p->has_water > 0 && pressure >= 611.657)
        {
            // Include temperate regions of a partially frozen or synchronous surface.
            // Annual conditions keep the geological scenario independent of the date.
            for (const auto& direction : {Point(1,0,0), Point(-1,0,0), Point(0,1,0), Point(0,-1,0), Point(0,0,1), Point(0,0,-1)})
            {
                const double temperature = annual_climate.temperature(direction.x, direction.y, direction.z, 0, true, false, false);
                if (temperature >= freezing && temperature < Tboil) liquid_water = true;
            }
        }
        TerrainContours contours = TerrainContours::from_physics(cel->volumetric_mean_radius,
            cel->mass * .001, annual_climate.mean_k, pressure, liquid_water, cel->rnd_seed);
        const Point contour_offset(61 * TerrainContours::variation(cel->rnd_seed ^ 0x68e31da4U),
            61 * TerrainContours::variation(cel->rnd_seed ^ 0xb5297a4dU),
            61 * TerrainContours::variation(cel->rnd_seed ^ 0x1b56c4e9U));
        const Point surface_offset(
            59 * TerrainContours::variation(cel->rnd_seed ^ 0x9e3779b9U),
            59 * TerrainContours::variation(cel->rnd_seed ^ 0x85ebca6bU),
            59 * TerrainContours::variation(cel->rnd_seed ^ 0xc2b2ae35U));
        const auto surface_noise = [&](double x, double y, double z, int octaves, double lacunarity, double gain)
        {
            return fBm(x + surface_offset.x, y + surface_offset.y, z + surface_offset.z,
                octaves, lacunarity, gain);
        };
        struct TerrainSample
        {
            double wx, wy, wz, field, roughness, detail;
        };
        const auto terrain_sample = [&](double sx, double sy, double sz, bool with_detail)
        {
            TerrainSample sample;
            sample.wx = sx * scale + (surface_noise(sx * warp_scale + 12.3, sy * warp_scale + 4.1, sz * warp_scale + 9.8, 3, lacunarity, .5) - .5) * warp_strength;
            sample.wy = sy * scale + (surface_noise(sx * warp_scale + 3.1, sy * warp_scale + 19.2, sz * warp_scale + 2.4, 3, lacunarity, .5) - .5) * warp_strength;
            sample.wz = sz * scale + (surface_noise(sx * warp_scale + 8.5, sy * warp_scale + 7.7, sz * warp_scale + 14.6, 3, lacunarity, .5) - .5) * warp_strength;
            sample.field = fBm(sample.wx * .58 + contour_offset.x, sample.wy * .58 + contour_offset.y,
                sample.wz * .58 + contour_offset.z, 3, lacunarity, .5);
            sample.roughness = contours.upland(sample.field);
            sample.detail = with_detail ? surface_noise(sample.wx, sample.wy, sample.wz, octaves,
                lacunarity, gain * (.3 + .7 * sample.roughness)) : .5;
            return sample;
        };
        // Calibrate province area on the sphere, without any dependence on waterline
        // or pixel resolution. This is the same field used by the volume solver.
        if (contours.strength > 0)
        {
            std::vector<double> fields;
            constexpr int rows = 32, columns = 64;
            fields.reserve(rows * columns);
            for (int row = 0; row < rows; ++row)
            {
                const double z = -1 + 2.0 * (row + .5) / rows;
                const double ring = std::sqrt(1 - z * z);
                for (int column = 0; column < columns; ++column)
                {
                    const double angle = 2 * _pi * (column + .5) / columns;
                    fields.push_back(terrain_sample(ring * std::cos(angle), ring * std::sin(angle), z, false).field);
                }
            }
            const size_t quantile = static_cast<size_t>(contours.lowland_fraction * (fields.size() - 1));
            std::nth_element(fields.begin(), fields.begin() + quantile, fields.end());
            contours.boundary = fields[quantile];
        }
        if (!p->preserve_loaded_parameters && !p->has_water_supplied && p->surface_water_model.is_object())
        {
            // Equal-area samples of this terrain fix the waterline before biome colors
            // are allocated. Sampling consumes no random draws and uses the same height
            // field as the main raster pass. Physical relief is stored in the water model.
            std::vector<double> heights;
            constexpr int rows = 64, columns = 128;
            heights.reserve(rows * columns);
            for (int row = 0; row < rows; ++row)
            {
                const double z = -1 + 2.0 * (row + 0.5) / rows;
                const double ring = std::sqrt(1 - z * z);
                for (int column = 0; column < columns; ++column)
                {
                    const double angle = 2 * _pi * (column + 0.5) / columns;
                    double height;
                    if (create_bump)
                    {
                        const double sx = ring * std::cos(angle), sy = ring * std::sin(angle);
                        const auto sample = terrain_sample(sx, sy, z, true);
                        const Point point(sx, sy, z);
                        double rise = 0;
                        for (const auto& vent : volcanoes)
                        {
                            if (volcanism::dot(point, vent.frame.center) >= std::cos(1.3 * vent.radius))
                                rise = std::max(rise, volcanism::profile(vent, point).relief);
                        }
                        height = contours.height(sample.detail, sample.field) + rise * inv_bump_scale;
                    }
                    else
                    {
                        const unsigned long ix = std::min(image_width - 1, static_cast<unsigned long>((column + 0.5) * image_width / columns));
                        const unsigned long iy = std::min(image_height - 1, static_cast<unsigned long>(std::acos(z) * image_height / _pi));
                        height = inv_bump_scale * bump_data[iy * image_width + ix] + 0.5;
                    }
                    heights.push_back(std::clamp(height, 0.0, 1.0));
                }
            }
            p->estimate_surface_water(false, heights);
        }
        LocalClimate climate = p->current_local_climate(true);
        // Habitat follows the sampled year/day cycle; activity follows the current surface state.
        const bool habitat_possible = p->has_water && pressure >= 611.657 && pressure < oneatm * 2000
            && (p->typeclass() == class_moon || p->mass > .02 * earth_mass);
        const bool simulated_life = p->resolve_sim_life(!p->preserve_loaded_parameters);
        const bool life_possible = habitat_possible && simulated_life;
        const bool microbial_only = life_possible && !p->simulated_land_plants_allowed();
        // Keep palette draws stable even when the life scenario suppresses vegetation.
        if (!p->simulated_surface_life_allowed())
            p->vegetation_r = p->vegetation_g = p->vegetation_b = 0;                    // prevent covering map with rocks in the color of impossible vegetation
        else if (!p->preserve_loaded_parameters && p->has_water && habitat_possible && texture_randomization_enabled()
            && !p->vegetation_r && !p->vegetation_g && !p->vegetation_b)
        {
            const auto* host = static_cast<Star*>(cel->get_light_center());
            RGB3 veg_color;
            if (host)
            {
                const Star* primary = host->multisys ? host->multisys->get_member('A') : nullptr;
                if (!primary && host->cenobj && host->cenobj->typeclass() == class_star)
                {
                    primary = static_cast<const Star*>(host->cenobj);
                }
                if (!primary) primary = host;
                const char* identity = primary->origname.empty() ? primary->name : primary->origname.c_str();
                uint32_t system_seed = 2166136261u;
                for (const char* c = identity; *c; ++c)
                {
                    system_seed = (system_seed ^ static_cast<unsigned char>(*c)) * 16777619u;
                }
                veg_color = generate_system_vegetation_color(&cel->rng, host->estimate_temperature(),
                    system_seed, primary->estimate_temperature());
            }
            else
            {
                veg_color = generate_vegetation_color(&cel->rng);
            }
            p->vegetation_r = veg_color.r;
            p->vegetation_g = veg_color.g;
            p->vegetation_b = veg_color.b;
            const auto temperatures = vegetation_temperature_range(cel->rng, p->local_climate(), bump_scale * .5);
            p->veg_min_temp = temperatures.first;
            p->veg_max_temp = temperatures.second;
        }
        climate.vegetation_min_k = p->veg_min_temp;
        climate.vegetation_max_k = p->veg_max_temp;
        const VegetationHabitat habitat(p->vegetation_seasons());
        if (p->has_water) inv_h2o_level = 1.0 / p->has_water;

        // A small per-planet palette of terrain "provinces" -- bright highlands against darker
        // basalt or tholin -- so the surface reads as distinct patches with ragged borders rather
        // than one continuous gradient.
        const bool enable_provinces = true;
        int num_provinces = 2 + (cel->cel_rand() % 3);                                  // 2-4 provinces
        double border_roughness = p->cel_frand(1.3, 2.9);                               // how jagged the border itself is
        double border_noise_scale = province_scale * p->cel_frand(3.5, 7.0);
        double mottle_zone = p->cel_frand(0.25, 0.4);                                   // how far the speckling reaches into each province; 1 = whole planet.
        cel->cel_rand(); // Keep the texture generator's random sequence stable.
        double hue_scale = province_scale * p->cel_frand(2.0, 4.0);                     // sub-regions within a single province
        double hue_amount = p->cel_frand(0.1, 0.3);                                     // subtle warm/cool wobble, green left alone
        double province_variability = p->cel_frand(0.25, 0.65);
        double province_rmult[4] = {1.0, 1.0, 1.0, 1.0};
        double province_gmult[4] = {1.0, 1.0, 1.0, 1.0};
        double province_bmult[4] = {1.0, 1.0, 1.0, 1.0};
        int tholin_province = cold_icy_world ? 0 : -1;
        for (int p_i = 0; p_i < num_provinces; ++p_i)
        {
            if (p_i == tholin_province)
            {
                // Reddish-brown tholin staining: red retained, blue heavily suppressed.
                double stain = p->cel_frand(0.5, 0.85);
                province_rmult[p_i] = 1.0 - stain * 0.53;
                province_gmult[p_i] = 1.0 - stain * 0.67;
                province_bmult[p_i] = 1.0 - stain * 0.81;
            }
            else if (cold_icy_world)
            {
                // Otherwise just brightness variation across the icy background -- no hue shift.
                double p_mult = 0.9 - p->cel_frand(0, 0.4);
                province_rmult[p_i] = p_mult;
                province_gmult[p_i] = p_mult;
                province_bmult[p_i] = p_mult;
            }
            else
            {
                double p_rmult = fmax(0.05, 0.8 + p->cel_frand(-province_variability, province_variability));
                double p_bmult = fmax(0.05, 0.8 + p->cel_frand(-province_variability, province_variability));
                double lo = fmin(p_rmult, p_bmult), hi = fmax(p_rmult, p_bmult);
                double p_gmult = p->cel_frand(lo, lo + 0.5 * (hi - lo));

                // cap to prevent weird colors
                p_gmult = fmin(p_gmult, 1.1 * p_rmult);
                p_bmult = fmin(p_bmult, 1.1 * p_gmult);

                province_rmult[p_i] = p_rmult;
                province_gmult[p_i] = p_gmult;
                province_bmult[p_i] = p_bmult;
            }
        }

        for (y = 0; y < image_height; ++y)
        {
            if (done || abort_load) { generating_fic_texture = false; return; }
            // Convert screen pixel coordinates to spherical angles
            v = (double)y / image_height;
            theta = v * _pi; // Latitude angle from 0 to PI

            for (x = 0; x < image_width; ++x)
            {
                u = (double)x / image_width;
                phi = u * 2.0 * _pi; // Longitude angle from 0 to 2PI

                // Map 2D texture coordinates to a 3D Sphere surface to avoid seam/polar stretching
                nx = sin(theta) * cos(phi);
                ny = sin(theta) * sin(phi);
                nz = cos(theta);

                idx = y * image_width + x;
                if (idx >= allocated)
                {
                    generating_fic_texture = false;
                    return;
                }

                // The raster and volume samples share precisely the same contour field.
                const auto sample = terrain_sample(nx, ny, nz, create_bump);
                const double wx = sample.wx, wy = sample.wy, wz = sample.wz;
                const double roughness_mask = sample.roughness;
                const double local_gain = gain * (.3 + .7 * roughness_mask);
                const double height = create_bump ? contours.height(sample.detail, sample.field) + bump_data[idx] * inv_bump_scale
                    : inv_bump_scale * bump_data[idx] + .5;
                height_value = create_bump ? std::clamp(height, 0.0, 1.0) : fmin(1.0, fmax(0.0, height));
                // Shield relief in meters can extend above the background terrain's range.
                if (create_bump) bump_data[idx] = bump_scale * (height - .5);

                // Tie albedo directly into the warped coordinate space
                albedo_value = surface_noise(wx * (province_scale / scale) + 5.2, wy * (province_scale / scale) + 1.3, wz * (province_scale / scale) + 2.7,
                    4, lacunarity, local_gain);

                if (enable_provinces)
                {
                    // Apply warped coordinates and mask the high-frequency ridges
                    // Use standard fBm. ridged_fBm mathematically generates veins/marrow.
                    grain_value = surface_noise(wx * 14.0 + 91.7, wy * 14.0 + 43.1, wz * 14.0 + 17.9,
                        4, lacunarity, local_gain);
                    grain_value = (grain_value - 0.5) * roughness_mask + 0.5; 
                    r_weight = fmin(1.0, fmax(0.0, 0.55 + 0.9 * (grain_value - 0.5)));
                    border_noise = surface_noise(nx * border_noise_scale + 61.4, ny * border_noise_scale + 8.8, nz * border_noise_scale + 29.6,
                        3, lacunarity, gain);

                    const double independent = std::clamp((albedo_value - .5) * 2.2 + .5, 0.0, 1.0);
                    const double province_field = contours.province(independent, height_value);
                    // Keep the high and low ends distinct instead of wrapping one into
                    // the other. Independent geology still breaks up each elevation band.
                    province_pos = std::clamp(province_field * num_provinces
                        + (border_noise - .5) * border_roughness * (1 - .7 * contours.province_coupling),
                        0.0, num_provinces - 1e-6);
                    province_idx = (int)province_pos;
                    if (province_idx >= num_provinces) province_idx = num_provinces - 1;
                    province_t = province_pos - province_idx;

                    edge_dist = fmin(province_t, 1.0 - province_t);
                    
                    // Cap mottle_zone below 0.5 so the blend finishes before the midpoint neighbor swap
                    mottle_zone = fmin(mottle_zone, 0.49); 
                    mottle_strength = fmax(0.0, 1.0 - edge_dist / mottle_zone);

                    // Adjust the multiplier (e.g., 15.0 for large chunks, 50.0 for fine sand)
                    double mottle_scale = scale * cel->cel_frand(60, 90); 
                    
                    // Evaluate in 3D space with arbitrary offsets to prevent correlation
                    mottle_noise = surface_noise(wx * mottle_scale + 11.1, wy * mottle_scale + 22.2, wz * mottle_scale + 33.3, 
                                       3, lacunarity, local_gain);

                    // Map mottle_strength [0..1] to an offset of [-0.75 .. 0.0]
                    // At the exact border (1.0), offset is 0.0 (pure 50/50 noise).
                    // At the inner edge (0.0), offset is -0.75 (heavily clamped to base province).
                    double blend_factor = mottle_noise + (mottle_strength - 1.0) * 0.75;
                    
                    blend_factor = fmax(0.0, fmin(1.0, blend_factor));
                    blend_factor = blend_factor * blend_factor * (3.0 - 2.0 * blend_factor);

                    double blend1 = 1.0 - blend_factor;
                    
                    neighbor_province_idx = (province_t < 0.5)
                        ? std::max(0, province_idx - 1)
                        : std::min(num_provinces - 1, province_idx + 1);
                    
                    rmult = blend1 * province_rmult[province_idx] + blend_factor * province_rmult[neighbor_province_idx];
                    gmult = blend1 * province_gmult[province_idx] + blend_factor * province_gmult[neighbor_province_idx];
                    bmult = blend1 * province_bmult[province_idx] + blend_factor * province_bmult[neighbor_province_idx];

                    hue_noise = surface_noise(nx * hue_scale + 71.2, ny * hue_scale + 34.9, nz * hue_scale + 6.1,
                        3, lacunarity, gain);
                    double hue_t = 2.0 * (hue_noise - 0.5);
                    rmult *= (1.0 + hue_amount * hue_t);
                    bmult *= (1.0 - hue_amount * hue_t);
                }
                else
                {
                    grain_value = surface_noise(wx * 14.0 + 91.7, wy * 14.0 + 43.1, wz * 14.0 + 17.9,
                        4, lacunarity, local_gain);
                    grain_value = (grain_value - 0.5) * roughness_mask + 0.5; 
                    r_weight = fmin(1.0, fmax(0.0, 0.55 + 0.9 * (grain_value - 0.5)));
                    border_noise = surface_noise(nx * border_noise_scale + 61.4, ny * border_noise_scale + 8.8, nz * border_noise_scale + 27.6,
                        3, lacunarity, gain);
                }

                if (p && p->has_water)
                {
                    const bool ocean = cel->type == waterworld || cel->type == hycean
                        || p->has_water >= 1 || height_value < p->has_water;
                    const auto surface = local_surface_state(climate, nx, ny, nz, bump_data[idx], ocean, salinity, pressure);
                    T_local = surface.temperature;
                    const double habitat_density = !ocean && life_possible
                        ? habitat.density(nx, ny, nz, bump_data[idx], p->veg_min_temp, p->veg_max_temp, freezing, Tboil) : 0;
                    // Sample irregular patches on the sphere so mats taper across their edges.
                    const double microbial_patch = microbial_only && habitat_density > 0
                        ? surface_noise(12 * nx + 17.3, 12 * ny + 31.7, 12 * nz + 11.9, 3, 2.1, .55) : 0;
                    const double vegetation_density = microbial_only
                        ? .4 * habitat_density * TerrainContours::smooth(.53, .71, microbial_patch) : habitat_density;
                    if (cel->type == waterworld || cel->type == hycean)
                    {
                        surface_materials[idx] = SurfaceMaterial::water;
                        // Deep ocean
                        red_data[idx] = fmin(255, 12+16*height_value);
                        green_data[idx] = fmin(255, 24+24*height_value);
                        blue_data[idx] = fmin(255, 32+128*height_value);
                    }
                    // Biome allocation based on height thresholds
                    else if (ocean && T_local < Tboil)
                    {   // Ocean
                        surface_materials[idx] = SurfaceMaterial::water;
                        sh = height_value*inv_h2o_level;
                        // sh *= (Tboil - T_base) / (Tboil - water_freezing);
                        sh = pow(sh, 3);                                                           // shallowness multiplied to show water optical density
                        red_data[idx] = fmin(255, 12+16*sh);
                        green_data[idx] = fmin(255, 24+168*sh);
                        blue_data[idx] = fmin(255, 192+32*sh);
                        // if (create_bump) bump_data[idx] = 0;
                    }
                    else if (!ocean && life_possible
                        && (p->vegetation_r || p->vegetation_g || p->vegetation_b)
                        && vegetation_density > 0)
                    {   // Forests
                        surface_materials[idx] = SurfaceMaterial::vegetation;
                        const double bare_red = T_local > p->veg_max_temp ? 220 : 110;
                        const double bare_green = T_local > p->veg_max_temp ? 200 : 90;
                        const double bare_blue = T_local > p->veg_max_temp ? 150 : 75;
                        red_data[idx] = fmin(255, (vegetation_density * p->vegetation_r
                            + (1 - vegetation_density) * bare_red * rmult) * r_weight);
                        green_data[idx] = fmin(255, (vegetation_density * p->vegetation_g
                            + (1 - vegetation_density) * bare_green * gmult) * r_weight);
                        blue_data[idx] = fmin(255, (vegetation_density * p->vegetation_b
                            + (1 - vegetation_density) * bare_blue * bmult) * r_weight);
                    }
                    else if (T_local > p->veg_max_temp)
                    {   // Beach or desert sand
                        red_data[idx] = fmin(255, 220 * rmult * r_weight);
                        green_data[idx] = fmin(255, 200 * gmult * r_weight);
                        blue_data[idx] = fmin(255, 150 * bmult * r_weight);
                    }
                    else
                    {
                        red_data[idx] = fmin(255, 110 * rmult * r_weight);
                        green_data[idx] = fmin(255, 90 * gmult * r_weight);
                        blue_data[idx] = fmin(255, 75 * bmult * r_weight);
                    }
                    if (surface_materials[idx] == SurfaceMaterial::vegetation && !surface.vegetation_active)
                    {
                        const double blend = .65 * (microbial_only ? vegetation_density / .4 : 1);
                        red_data[idx] = (1 - blend) * red_data[idx] + blend * 105;
                        green_data[idx] = (1 - blend) * green_data[idx] + blend * 85;
                        blue_data[idx] = (1 - blend) * blue_data[idx] + blend * 60;
                    }
                    const double frost = surface.ice;
                    if (ocean && (surface.frozen_surface || frost >= .5)) surface_materials[idx] = SurfaceMaterial::ice;
                    else if (!ocean && frost >= .5) surface_materials[idx] = SurfaceMaterial::frost;
                    else if (ocean && surface.evaporated_surface)
                    {
                        surface_materials[idx] = SurfaceMaterial::ground;
                        const auto basin = exposed_basin_color(nx, ny, nz);
                        red_data[idx] = basin[0];
                        green_data[idx] = basin[1];
                        blue_data[idx] = basin[2];
                    }
                    red_data[idx] = (1 - frost) * red_data[idx] + frost * (ocean ? procedural_sea_ice_color[0] : 192 + 63 * r_weight);
                    green_data[idx] = (1 - frost) * green_data[idx] + frost * (ocean ? procedural_sea_ice_color[1] : 224 + 31 * r_weight);
                    blue_data[idx] = (1 - frost) * blue_data[idx] + frost * (ocean ? procedural_sea_ice_color[2] : 240 + 15 * r_weight);
                }
                else
                {
                    // Lifeless planet or moon
                    red_data[idx] = (unsigned char)(fmin(255, rgb.r * rmult * r_weight + radd));
                    green_data[idx] = (unsigned char)(fmin(255, rgb.g * gmult * r_weight + gadd));
                    blue_data[idx] = (unsigned char)(fmin(255, rgb.b * bmult * r_weight + badd));
                }

                if ((fresh_ultramafic || resurfacing > 0) && surface_materials[idx] == SurfaceMaterial::ground)
                {
                    const double deposits = surface_noise(5.3 * nx + 2 * border_noise + 19.7, 5.3 * ny + 2 * grain_value + 63.2,
                        5.3 * nz + 48.1, 4, 2.2, .53);
                    const double plains = TerrainContours::smooth(.30, .54, deposits);
                    // Low reflectance mafic plains with older mantled uplands.
                    const double stone = 117 - 37 * plains + 26 * (std::clamp(grain_value, 0.0, 1.0) - .5)
                        + resurfacing * (19 * plains - 15);
                    const double cover = fresh_ultramafic ? 1 : resurfacing * plains;
                    const double green_tint = fresh_ultramafic ? 3 : 0;
                    red_data[idx] = static_cast<unsigned char>((1 - cover) * red_data[idx] + cover * (stone + 2));
                    green_data[idx] = static_cast<unsigned char>((1 - cover) * green_data[idx] + cover * (stone + green_tint));
                    blue_data[idx] = static_cast<unsigned char>((1 - cover) * blue_data[idx] + cover * (stone - 9));
                }

            }
        }

        if (create_bump && !fresh_ultramafic) stamp_craters(cel, bump_scale);
        if (p->atm && p->atm->comp && p->atm->comp->SO2_portion > 0)
        {
            for (auto& vent : volcanoes)
            {
                const Point at = vent.frame.center;
                const double temperature = annual_climate.temperature(at.x, at.y, at.z, 0, false, false, false);
                vent.so2_frost = volcanism::retains_so2_frost(temperature, pressure * p->atm->comp->SO2_portion);
            }
        }
        paint_volcanic_surface(volcanoes, radius_m, p->tidal_heat_flux());
        water_phase = std::make_shared<SurfacePhase>();
        water_phase->climate = climate;
        initial_surface_climate = std::make_shared<LocalClimate>(climate);
        water_phase->climate_epoch = simnow;
        water_phase->salinity = salinity;
        water_phase->pressure = pressure;

        // A terrain waterline is not a new albedo measurement. Recoloring BV here
        // would change the coupled climate and water budget after basin calibration.
        if (!p->preserve_loaded_parameters && !p->is_bv_observed && !p->lock_bv_color && !p->surface_water_model.is_object())
            cel->BV_color = 0.9 - p->has_water - bv_correction;

    }
    catch (...)
    {
        generating_fic_texture = false;
        return;
    }

    lock.unlock();
    generating_fic_texture = false;
    calibrate_texture_bv(cel, input_bv);
    procedurally_generated = true;
    touch_gen();
    if (water_phase) water_phase->generation = gen;
    initial_climate_generation = gen;

    // Deferred to the end so as to avoid the mutex lock.
    if (want_overcast_sky && !p->cloud_map)
    {
        p->cloud_map = new Map(cel);
        p->cloud_map->generate_overcast_sky(cel);
    }
    generate_surface_rings(cel);
    cel->generate_water_clouds();
    cel->update_texture_color();
}

void Map::generate_surface_rings(CelestialObject *cel)
{
    Planet *p = static_cast<Planet*>(cel);
    if (cel->typeclass() == class_planet)
    {
        p->generate_ring_parameters();
    }
    else if (!p->preserve_loaded_parameters)
    {
        p->ring_radius = 0;
    }

    if (p->ring_radius)
    {
        // Generate a ring texture and a ring transparency map using ring_inner_radius/ring_radius and ring_mean_opacity.
        if (p->ring_map)
        {
            delete p->ring_map;
        }
        if (p->ringx_map)
        {
            delete p->ringx_map;
        }

        p->ring_map = new Map(p);
        p->ringx_map = new Map(p);

        p->ring_map->generate_ring_map(p, p->ring_radius / p->volumetric_mean_radius * 1024,
            p->ring_inner_radius/p->ring_radius, p->ring_mean_opacity, p->ringx_map);
    }
}

void alienorum::Map::generate_lava_map(CelestialObject *cel, bool is_night)
{
    if (render_saved_planet(cel, [this, is_night](CelestialObject* working) { generate_lava_map(working, is_night); })) return;
    std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
    std::unique_lock<std::mutex> lock(mtx);
    try
    {
        generating_fic_texture = true;
        gen = 0;
        active_caldera_floor.clear();
        Planet *p = (Planet*)cel;
        cel->randomize();

        // The day map owns the relief; the night map follows the same terrain.
        Map *surface = is_night ? cel->surf_map : nullptr;
        if (is_night && (!surface || surface == this || !surface->is_complete() || !surface->has_bump_data()))
        {
            generating_fic_texture = false;
            return;
        }
        const bool create_bump = !is_night && !bump_data;
        if (is_night)
        {
            image_height = surface->image_height;
            image_width = surface->image_width;
            delete[] bump_data;
            bump_data = nullptr;
        }
        else if (create_bump)
        {
            image_height = cel->fictitious_map_height;
            image_width = image_height * 2;
        }
        else
        {
            cel->fictitious_map_height = image_height;
        }

        lat_scale = (double)image_height / _pi;
        lon_scale = (double)image_width / (_pi * 2);
        inv_lat_scale = 1.0 / lat_scale;
        inv_lon_scale = 1.0 / lon_scale;

        allocated = image_height * image_width;
        delete[] red_data;
        delete[] green_data;
        delete[] blue_data;
        red_data = green_data = blue_data = nullptr;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];

        const double bump_scale = p->m_bump_scale = p->estimate_bump_scale();
        const double inv_bump_scale = bump_scale > 0.0 ? 1.0 / bump_scale : 0.0;
        if (!bump_data) bump_data = new double[allocated];
        if (is_night) memcpy(bump_data, surface->bump_data, allocated * sizeof(double));
        std::cout << "Allocated " << allocated << " pixels for fictitious lava "
            << (is_night ? "night" : "day") << " map." << std::endl;
        lock.unlock();

        const double terrain_scale = cel->cel_frand(1.8, 3.2);
        const double offset_x = cel->cel_frand(0.0, 100.0);
        const double offset_y = cel->cel_frand(0.0, 100.0);
        const double offset_z = cel->cel_frand(0.0, 100.0);

        const LocalClimate climate = p->current_local_climate(true);
        // Both textures cover the globe. Sample representative day and night ground
        // temperatures and let the lighting pass place each texture on its hemisphere.
        const double side = is_night ? -1 : 1;
        const double surface_k = climate.temperature(side * climate.sun_x, side * climate.sun_y,
            side * climate.sun_z, climate.sea_level_m, false);
        // Active fissures retain an incandescence contribution from the world's thermal baseline.
        const double heat = .5 * (surface_k / (surface_k + 1500.0) + climate.mean_k / (climate.mean_k + 1500.0));
        const double emission = is_night ? (0.10 + 0.22 * heat) : (0.65 + 0.35 * heat);
        LavaFissures lava_fissures(static_cast<std::uint32_t>(cel->rnd_seed));

        // Fill in glowing hot lava.
        unsigned long x, y, y1, idx;
        double height;
        RGB3 rgb;
        for (y = 0; y < image_height; y++)
        {
            if (done || abort_load)
            {
                generating_fic_texture = false;
                return;
            }
            y1 = y * image_width;
            double v = (double)y / (double)image_height;
            double theta = v * _pi;
            double sin_th = sin(theta);
            double cos_th = cos(theta);

            for (x = 0; x < image_width; x++)
            {
                idx = y1 + x;
                double u = (double)x / (double)image_width;
                double phi = u * 2.0 * _pi;
                double nx = sin_th * cos(phi);
                double ny = sin_th * sin(phi);
                double nz = cos_th;

                const double total_fissure = lava_fissures.intensity(nx, ny, nz);
                if (create_bump)
                {
                    const double warp = fBm(nx * 2.0 + offset_x, ny * 2.0 + offset_y,
                        nz * 2.0 + offset_z, 3, 2.0, 0.5) - 0.5;
                    height = fBm(nx * terrain_scale + offset_x + warp,
                        ny * terrain_scale + offset_y + warp,
                        nz * terrain_scale + offset_z + warp, 6, 2.0, 0.5);
                    // Basalt highlands surround smooth lowlands and recessed fractures.
                    height = std::clamp(0.5 + (height - 0.5) * 1.8 - total_fissure * 0.08, 0.0, 1.0);
                    bump_data[idx] = bump_scale * (height - 0.5);
                }
                else
                {
                    height = std::clamp(0.5 + inv_bump_scale * bump_data[idx], 0.0, 1.0);
                }

                // Volcanic calderas and mantle plume hotspots.
                const double vent_val = sin(nx * 6.5 + 12.1) * cos(ny * 6.5 + 34.5) * sin(nz * 6.5 + 56.7);
                const double vent_intensity = vent_val > 0.64
                    ? pow((vent_val - 0.64) / 0.36, 2.0) : 0.0;

                // Magma crust fraction:
                // Chilled crust forms dark basalt rafts with low thermal emission.
                // Active incandescence is concentrated in fissures, caldera hotspots,
                // and lowland magma basins.
                double lava_activity = fmax(total_fissure, vent_intensity * 0.85);
                if (height < 0.44)
                {
                    double basin_dep = (0.44 - height) / 0.44;
                    lava_activity = fmax(lava_activity, basin_dep * 0.75);
                }
                // Temperature scales emission without filling the crust with a uniform
                // molten color. Fractures, basins, and calderas retain their contrast.

                // Chilled crust: dark basalt with faint crimson warmth near cracks
                if (lava_activity < 0.08)
                {
                    double t_crust = lava_activity / 0.08;
                    rgb.r = (unsigned char)(8 + 24 * t_crust);
                    rgb.g = (unsigned char)(3 + 8 * t_crust);
                    rgb.b = (unsigned char)(2 + 4 * t_crust);
                }
                else if (lava_activity < 0.35)
                {
                    // Incandescent cherry-red to deep vermilion
                    double t = (lava_activity - 0.08) / 0.27;
                    rgb.r = (unsigned char)fmin(255.0, 32.0 + 195.0 * t);
                    rgb.g = (unsigned char)fmin(255.0, 11.0 + 45.0 * t);
                    rgb.b = (unsigned char)fmin(255.0, 6.0 + 10.0 * t);
                }
                else if (lava_activity < 0.75)
                {
                    // Vibrant molten orange to fiery gold
                    double t = (lava_activity - 0.35) / 0.40;
                    rgb.r = 255;
                    rgb.g = (unsigned char)fmin(255.0, 56.0 + 120.0 * t);
                    rgb.b = (unsigned char)(16.0 + 14.0 * t);
                }
                else
                {
                    // Intense incandescent golden-amber core (never solid white)
                    double t = fmin(1.0, (lava_activity - 0.75) / 0.25);
                    rgb.r = 255;
                    rgb.g = (unsigned char)(176.0 + 14.0 * t);
                    rgb.b = (unsigned char)(30.0 + 10.0 * t);
                }

                rgb.r = (unsigned char)(rgb.r * emission);
                rgb.g = (unsigned char)(rgb.g * emission);
                rgb.b = (unsigned char)(rgb.b * emission);

                if (!is_night)
                {
                    // Reflected basalt remains visible in daylight; night carries emission.
                    const double crust = (1.0 - lava_activity) * (0.6 + 0.4 * height);
                    rgb.r = (unsigned char)fmin(255.0, rgb.r + 34.0 * crust);
                    rgb.g = (unsigned char)fmin(255.0, rgb.g + 30.0 * crust);
                    rgb.b = (unsigned char)fmin(255.0, rgb.b + 32.0 * crust);
                }

                red_data[idx] = rgb.r;
                green_data[idx] = rgb.g;
                blue_data[idx] = rgb.b;
            }
        }
    }
    catch (...)
    {
        generating_fic_texture = false;
        return;
    }

    generating_fic_texture = false;
    procedurally_generated = true;
    touch_gen();
    if (!is_night)
    {
        generate_surface_rings(cel);
        cel->update_texture_color();
    }
}

void Map::stamp_craters(CelestialObject *cel, double bump_scale)
{
    assert(cel->typeclass() == class_planet || cel->typeclass() == class_moon);
    Planet *p = (Planet*)cel;

    double atmosphere_factor = 1.0 / (1.0 + p->get_surface_pressure() * inv_oneatm * 3.0);
    double belt_factor = 1.0;
    CelestialObject *lc = p->get_light_center();
    if (lc && lc->typeclass() == class_star)
    {
        Star *host_star = (Star*)lc;
        belt_factor = CosmicShore::debris_bombardment_factor(*host_star);
    }
    double bombardment_factor = atmosphere_factor * belt_factor;

    const double crater_count = (p->type == lavaworld ? 3 : 300) * bombardment_factor;
    const int num_craters = static_cast<int>(crater_count);
    if (num_craters < 1) return;

    double planet_radius = cel->volumetric_mean_radius;
    if (!(planet_radius > 0) || !std::isfinite(planet_radius) || !(bump_scale > 0) || !std::isfinite(bump_scale)) return;
    double min_diam = 50.0;                                                 // meters.
    double max_diam = fmin(planet_radius * 0.3, 900000.0);                  // cap basins at ~900 km or 30% of the planet, whichever is smaller
    const double gravity = G * cel->mass / (planet_radius * planet_radius);
    const double transition = CraterProfile::transition_diameter(gravity, cel->type == icy);
    // Preserve the map's existing pressure-dependent rendering relief convention.
    const double relief_scale = bump_scale / (.001 * planet_radius / log(20.0));

    std::vector<Crater> craters(num_craters);
    for (int i = 0; i < num_craters; ++i)
    {
        if (done || abort_load) { generating_fic_texture = false; return; }
        Crater &c = craters[i];

        double z = cel->cel_frand(-1, 1), phi = cel->cel_frand(0, 2 * _pi), r = sqrt(fmax(0.0, 1 - z * z));
        c.cx = r * cos(phi);
        c.cy = r * sin(phi);
        c.cz = z;

        // Heavily skewed toward small craters, like real crater size-frequency distributions.
        double diam = min_diam + (max_diam - min_diam) * pow(cel->cel_frand(0, 1), 5);
        c.angular_radius = fmax(1e-10, (diam * 0.5) / planet_radius);

        c.depth = CraterProfile::depth(diam) * relief_scale * cel->cel_frand(.35, 1.0);
        c.rim_height = c.depth * cel->cel_frand(0.15, 0.35);
        c.rim_width = cel->cel_frand(0.15, 0.3);
        c.reach_factor = 1.0 + 3.0 * c.rim_width;
        c.central_peak = (diam > transition) ? c.depth * cel->cel_frand(0.2, 0.4) : 0.0;

        c.has_rays = (diam > max_diam * 0.67) && (cel->cel_frand(0, 1) < 0.01 * fmin(1.0, bombardment_factor));
        c.ray_freq = cel->cel_frand(5, 10);
        c.ray_phase = cel->cel_frand(0, 2 * _pi);
        c.ray_sharpness = cel->cel_frand(6, 14);
        c.ray_extent_factor = c.reach_factor + cel->cel_frand(3.0, 7.0);        // rays reach much farther than the rim/ejecta blanket

        double refx = 0, refy = 0, refz = 1;
        if (fabs(c.cz) > 0.9) { refx = 1; refy = 0; refz = 0; }
        c.ex = refy * c.cz - refz * c.cy;
        c.ey = refz * c.cx - refx * c.cz;
        c.ez = refx * c.cy - refy * c.cx;
        double elen = sqrt(c.ex * c.ex + c.ey * c.ey + c.ez * c.ez);
        c.ex /= elen; c.ey /= elen; c.ez /= elen;
        c.tnx = c.cy * c.ez - c.cz * c.ey;
        c.tny = c.cz * c.ex - c.cx * c.ez;
        c.tnz = c.cx * c.ey - c.cy * c.ex;
    }

    // Buried impacts leave the random sequence for later map features intact.
    const double crater_retention = 1 - .95 * volcanic_resurfacing(tidal_volcanic_activity(*p));
    craters.resize(static_cast<size_t>(crater_count * crater_retention));
    for (const Crater &c : craters)
    {
        if (c.angular_radius * image_height / _pi < .6) continue;
        double theta_c = acos(fmax(-1.0, fmin(1.0, c.cz)));
        double phi_c = atan2(c.cy, c.cx);
        if (phi_c < 0) phi_c += 2 * _pi;

        double reach = 1.05 * c.angular_radius * (c.has_rays ? c.ray_extent_factor : c.reach_factor);
        double theta_lo = fmax(0.0, theta_c - reach), theta_hi = fmin(_pi, theta_c + reach);
        long y_lo = (long)(theta_lo / _pi * image_height) - 1;
        long y_hi = (long)(theta_hi / _pi * image_height) + 1;
        if (y_lo < 0) y_lo = 0;
        if (y_hi >= (long)image_height) y_hi = image_height - 1;

        for (long y = y_lo; y <= y_hi; ++y)
        {
            double theta = ((double)y / image_height) * _pi;
            double sin_theta = sin(theta);
            double phi_reach = (sin_theta < 0.05) ? _pi : fmin(_pi, reach / sin_theta);

            long x_span = (long)(phi_reach / (2 * _pi) * image_width) + 1;
            long x_center = (long)(phi_c / (2 * _pi) * image_width);

            for (long xi = -x_span; xi <= x_span; ++xi)
            {
                long x = ((x_center + xi) % (long)image_width + (long)image_width) % (long)image_width;
                double u = (double)x / image_width, phi = u * 2.0 * _pi;
                double px = sin(theta) * cos(phi), py = sin(theta) * sin(phi), pz = cos(theta);

                double dot = fmax(-1.0, fmin(1.0, px * c.cx + py * c.cy + pz * c.cz));
                double d = acos(dot);
                double r = d / c.angular_radius;
                const double east = px * c.ex + py * c.ey + pz * c.ez;
                const double north = px * c.tnx + py * c.tny + pz * c.tnz;
                const double bearing = atan2(east, north);
                r /= 1 + .025 * sin(5 * bearing + c.ray_phase) + .015 * sin(11 * bearing - c.ray_phase);
                if (r > c.reach_factor && !(c.has_rays && r <= c.ray_extent_factor)) continue;

                double bump_delta = 0.0, color_mult = 1.0;
                if (r < c.reach_factor)
                {
                    const bool peak_ring = 2 * c.angular_radius * planet_radius > 12 * transition;
                    bump_delta = CraterProfile::elevation(r, c.depth, c.rim_height, c.rim_width, c.central_peak, peak_ring);
                    const double freshness = c.depth > 0 ? (c.rim_height / c.depth - .15) / .20 : 0;
                    const double patch = .5 + .5 * sin(3 * bearing + c.ray_phase);
                    color_mult = CraterProfile::rim_albedo(r, c.rim_width, freshness, patch);
                }

                unsigned long idx = y * image_width + x;
                if (idx >= allocated) continue;

                // Rays are ejecta outside the crater, reaching far past the rim and fading in
                // gradually in thin bright streaks.
                int rayr = 0, rayg = 0, rayb = 0;
                if (red_data[idx] > 0.6*blue_data[idx])                 // No rays on the ocean floor.
                {
                    if (c.has_rays && r > 1.0)
                    {
                        double ray_r = (r - 1.0) / (c.ray_extent_factor - 1.0);
                        if (ray_r <= 1.0)
                        {
                            double comp_e = px * c.ex + py * c.ey + pz * c.ez;
                            double comp_n = px * c.tnx + py * c.tny + pz * c.tnz;
                            double bearing = atan2(comp_e, comp_n);
                            double lobe = pow(fabs(cos(c.ray_freq * (bearing - c.ray_phase))), c.ray_sharpness);
                            double ray_falloff = pow(fmax(0.0, 1.0 - ray_r), 2.0);
                            double ray_strength = 0.35 * lobe * ray_falloff;
                            rayr = 250 * ray_strength;
                            rayg = 244 * ray_strength;
                            rayb = 236 * ray_strength;
                            color_mult *= (1.0 - ray_strength);
                        }
                    }
                }

                bump_data[idx] += bump_delta;
                // Final crater relief can move a thin-atmosphere basin above its
                // boiling point. Its pigment and material must describe the same state.
                if (surface_materials.size() == allocated && surface_materials[idx] == SurfaceMaterial::water
                    && initial_surface_climate && water_phase)
                {
                    const auto state = local_surface_state(*initial_surface_climate, px, py, pz,
                        bump_data[idx], true, water_phase->salinity, water_phase->pressure);
                    if (state.evaporated_surface)
                    {
                        surface_materials[idx] = SurfaceMaterial::ground;
                        const auto basin = exposed_basin_color(px, py, pz);
                        red_data[idx] = basin[0];
                        green_data[idx] = basin[1];
                        blue_data[idx] = basin[2];
                    }
                }
                if (color_mult != 1.0)
                {
                    red_data[idx]   = (unsigned char)fmin(255, red_data[idx]   * color_mult + rayr);
                    green_data[idx] = (unsigned char)fmin(255, green_data[idx] * color_mult + rayg);
                    blue_data[idx]  = (unsigned char)fmin(255, blue_data[idx]  * color_mult + rayb);
                }
            }
        }
    }
}

void Map::generate_gas_giant_map(CelestialObject *cel)
{
    // Physical color calibration is fixed for this texture, independent of the view.
    const double color_correction = bv_correction;
    if (render_saved_planet(cel, [this](CelestialObject* working) { generate_gas_giant_map(working); })) return;
    int num_bands, lr;
    bool tidal_locked_to_star;
    bool add_storm;
    double stormlat, stormlon;
    double variability, BV;
    Color col;
    RGB3 rgb;
    Planet *p = (Planet*)cel;
    cel->randomize();

    std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(123,259)));
    mtx.lock();
    try
    {
        generating_fic_texture = true;

        lr = cel->fictitious_map_height;
        BV = cel->BV_color;
        image_height = lr;
        image_width = image_height * 2;

        allocated = image_height * image_width;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];
        lat_scale = image_height / _pi;
        lon_scale = image_width / (_pi * 2);
        inv_lat_scale = 1.0 / lat_scale;
        inv_lon_scale = 1.0 / lon_scale;
        std::cout << "Allocated " << allocated << " pixels for fictitious gas giant map." << std::endl;

        if (!p->preserve_loaded_parameters)
            p->ensure_atmosphere()->ensure_composition()->generate_fictitious_for_planet(p->type);
        tidal_locked_to_star = p->orbit && p->orbit->center && p->orbit->center->type == star 
            && (fabs((p->sidereal_rotational_period / p->orbit->period) - 1) < 0.01);

        cel->randomize();
        variability = cel->cel_frand(0.2, 0.4);
        num_bands = cel->cel_rand() % 9 + 7;
        if (cel->type == clearskies)
        {
            variability = 0;
            std::cout << p->name << " BV=" << BV << std::endl;
        }
        else if (cel->type == ice_giant)
        {
            num_bands = std::max(2, num_bands/4);
            variability /= 4;
            // BV -= 0.5;
        }

        if (p->has_spectral_giant_color())
        {
            const auto& spectral = p->giant_color_model["rgb"];
            col = Color(spectral[0].get<double>(), spectral[1].get<double>(), spectral[2].get<double>());
        }
        else col = Color::color_from_magnitude_indices(0, BV, BV, default_brightness, color_correction);
        col.normalize(1);
        rgb = Color::rgb_from_color(col, pow(p->albedo, 0.25), 1.0 / default_gamma, false);
        /* std::cout << cel->name << " BV=" << BV
            << " color=" << col.red << "," << col.green << "," << col.blue << " albedo=" << p->albedo << " rgb=" << rgb << std::endl; */

        add_storm = !tidal_locked_to_star && (cel->type != clearskies) && (cel->cel_frand(0, 1) < 0.2);
        stormlat = cel->cel_frand(0.3, 0.7);
        stormlon = cel->cel_frand(0.2, 0.8);            // storms get cut off if straddling the dateline
    }
    catch (...)
    {
        generating_fic_texture = false;
        mtx.unlock();
        return;
    }
    mtx.unlock();

    // Restore the original per-band palette and random stream, including the
    // former major-storm size draw before the palette draws.
    cel->cel_frand(0.29, 0.71);
    std::vector<std::array<double, 3>> band_colors;
    for (int band = 0; band < num_bands; ++band)
    {
        double red = 1 - cel->cel_frand(0, .5 * variability);
        double blue = 1 - cel->cel_frand(0, variability);
        if (rgb.r > rgb.b && red < blue) std::swap(red, blue);
        const double green = cel->cel_frand(std::min(red, blue), std::max(red, blue));
        if (p->has_spectral_giant_color())
        {
            const auto& channels = p->giant_color_model["band_rgb"][band % 8];
            Color spectral(channels[0].get<double>(), channels[1].get<double>(), channels[2].get<double>());
            spectral.normalize(1);
            const double brightness = (red + green + blue) / 3;
            const auto color = Color::rgb_from_color(spectral, pow(p->albedo, .25) * brightness, 1.0 / default_gamma, false);
            band_colors.push_back({double(color.r), double(color.g), double(color.b)});
        }
        else band_colors.push_back({double(int(rgb.r * red)), double(int(rgb.g * green)), double(int(rgb.b * blue))});
    }
    const GiantCloudStyle style = cel->type == clearskies ? GiantCloudStyle::clear
        : tidal_locked_to_star ? GiantCloudStyle::synchronous
        : cel->type == ice_giant ? GiantCloudStyle::hazy : GiantCloudStyle::banded;
    const double jet_shear = tidal_locked_to_star ? 2.9e5 / cel->sidereal_rotational_period : 0;
    GiantClouds clouds(cel->rnd_seed, {double(rgb.r), double(rgb.g), double(rgb.b)}, num_bands,
        variability, style, add_storm, (.5 - stormlat) * _pi, stormlon * 2 * _pi,
        band_colors, jet_shear, cel->oblateness);
    const double angular_pixel = _pi / image_height;
    for (unsigned long y = 0; y < image_height; ++y)
    {
        if (done || abort_load) { generating_fic_texture = false; return; }
        const double latitude = half_pi - y * angular_pixel;
        for (unsigned long x = 0; x < image_width; ++x)
        {
            const auto color = clouds.sample(2 * _pi * x / image_width, latitude, angular_pixel);
            const size_t index = y * image_width + x;
            red_data[index] = color[0];
            green_data[index] = color[1];
            blue_data[index] = color[2];
        }
    }

    generating_fic_texture = false;
    // Keep the physical palette target independent of the displayed zero point.
    calibrate_texture_bv(cel, p->has_spectral_giant_color()
        ? p->giant_color_model["BV"].get<double>() : BV);
    procedurally_generated = true;
    touch_gen();
    cel->update_texture_color();
    p->generate_ring_parameters();

    if (p->ring_radius)
    {
        // Generate a ring texture and a ring transparency map using ring_inner_radius/ring_radius and ring_mean_opacity.
        if (p->ring_map) delete p->ring_map;
        if (p->ringx_map) delete p->ringx_map;

        p->ring_map = new Map(p);
        p->ringx_map = new Map(p);

        p->ring_map->generate_ring_map(p, p->ring_radius / p->volumetric_mean_radius * 1024,
            p->ring_inner_radius/p->ring_radius, p->ring_mean_opacity, p->ringx_map);
    }
}

void alienorum::Map::generate_overcast_sky(CelestialObject *cel)
{
    cel->randomize();
    Planet *p = (Planet*)cel;
    double zonal, scale, shear, sweep_exp, warp_amt, polar_k, contrast, mottle_scale, mottle_amt;
    bool tidal_locked_to_star;
    RGB3 rgb, deep;
    const CloudClimate cloud_climate = CloudClimate::prepare(*p);
    const CloudLayer cloud_layer = cloud_climate.valid ? cloud_climate.at(1, 0, 0) : CloudLayer();

    std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
    mtx.lock();
    try
    {
        generating_fic_texture = true;
        int lr = cel->fictitious_map_height;
        image_height = lr;
        image_width = image_height * 2;

        allocated = image_height * image_width;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];
        lat_scale = image_height / _pi;
        lon_scale = image_width / (_pi * 2);
        inv_lat_scale = 1.0 / lat_scale;
        inv_lon_scale = 1.0 / lon_scale;
        std::cout << "Allocated " << allocated << " pixels for fictitious overcast sky map." << std::endl;

        rgb = RGB3( (unsigned char)cel->cel_frand(242, 249), (unsigned char)cel->cel_frand(234, 243), (unsigned char)cel->cel_frand(214, 228) );
        if (cloud_layer.condensate != CloudCondensate::sulfuric_acid) rgb = RGB3(244, 246, 249);

        tidal_locked_to_star = p->orbit && p->orbit->center && p->orbit->center->type == star
            && (fabs((p->sidereal_rotational_period / p->orbit->period) - 1) < 0.01);

        cel->randomize();

        deep = RGB3((unsigned char)(rgb.r * cel->cel_frand(0.78, 0.86)),
                    (unsigned char)(rgb.g * cel->cel_frand(0.66, 0.75)),
                    (unsigned char)(rgb.b * cel->cel_frand(0.44, 0.56)));
        if (cloud_layer.condensate != CloudCondensate::sulfuric_acid) deep = RGB3(195, 199, 205);

        zonal = cel->cel_frand(5.0, 9.0);
        scale = cel->cel_frand(1.6, 2.6);

        shear = cel->cel_frand(1.5, 4.0);
        sweep_exp = cel->cel_frand(1.0, 1.6);

        warp_amt = cel->cel_frand(0.5, 1.1);
        polar_k = cel->cel_frand(1.8, 3.6);               // how tightly the bright hood hugs the poles
        contrast = cel->cel_frand(0.38, 0.62);            // still low -- this is haze, not weather

        mottle_scale = scale * cel->cel_frand(2.5, 4.5);
        mottle_amt = cel->cel_frand(0.04, 0.10);
        zonal *= 0.6 + 0.4 * std::clamp(cloud_climate.rotation, 0.0, 2.0);
        contrast *= 0.5 + 0.5 / (1 + cloud_layer.optical_depth / 20);
    }
    catch (...)
    {
        generating_fic_texture = false;
        mtx.unlock();
        return;
    }
    mtx.unlock();

    double u, v, theta, phi, phi_s, sin_theta, cos_theta, nx, ny, nz;
    double ax, ay, az, wx, wy, n, band, t, mottle, psi;
    unsigned int x, y, idx;

    for (y = 0; y < image_height; ++y)
    {
        if (done || abort_load) { generating_fic_texture = false; return; }
        v = (double)y / image_height;
        theta = v * _pi;
        sin_theta = sin(theta);
        cos_theta = cos(theta);                     // = sin(latitude), signed, +1 at the north pole

        for (x = 0; x < image_width; ++x)
        {
            u = (double)x / image_width;
            phi = u * 2.0 * _pi;

            phi_s = phi + shear * pow(fabs(cos_theta), sweep_exp);
            nx = sin_theta * cos(phi_s);
            ny = sin_theta * sin(phi_s);
            nz = cos_theta;

            idx = y * image_width + x;
            if (idx >= allocated) break;

            // Anisotropic sampling: slow along longitude, ordinary along latitude.
            ax = nx * scale / zonal;
            ay = ny * scale / zonal;
            az = nz * scale;

            // Domain warping, itself stretched the same way, for the wispy drawn-out filaments a
            // plain fBm never produces on its own.
            wx = fBm(ax + 5.2, ay + 1.3, az + 2.7, 3, 2.0, 0.5) - 0.5;
            wy = fBm(ax + 9.1, ay + 4.4, az + 7.3, 3, 2.0, 0.5) - 0.5;
            n = fBm(ax + warp_amt * wx * 3.0, ay + warp_amt * wx * 3.0, az + warp_amt * wy * 0.8,
                4, 2.0, 0.55);

            if (tidal_locked_to_star)
            {
                psi = find_3D_angle(Point(nx, ny, nz), xaxis, center);
                band = pow(fmax(0.0, cos(psi)) * 0.5 + 0.5, polar_k);
            }
            else
            {
                band = pow(fabs(cos_theta), polar_k);       // 0 at the equator, 1 at the poles
            }

            mottle = fBm(nx * mottle_scale + 31.7, ny * mottle_scale + 12.9, nz * mottle_scale + 44.1,
                2, 2.0, 0.5) - 0.5;

            t = band + contrast * (n - 0.5) + mottle_amt * mottle;
            if (t < 0) t = 0;
            else if (t > 1) t = 1;

            red_data[idx]   = (unsigned char)(deep.r + (rgb.r - deep.r) * t);
            green_data[idx] = (unsigned char)(deep.g + (rgb.g - deep.g) * t);
            blue_data[idx]  = (unsigned char)(deep.b + (rgb.b - deep.b) * t);
        }
    }

    generating_fic_texture = false;
    procedurally_generated = true;
    touch_gen();
    cel->update_texture_color();
}

void CelestialObject::generate_water_clouds()
{
    if (render_saved_planet(this, [](CelestialObject* working) { working->generate_water_clouds(); })) return;
    // Surface regeneration and the loader can both reach this fallback.
    std::lock_guard<std::mutex> lock(mtx);
    const cel_obj_class cls = typeclass();
    if ((cls != class_planet && cls != class_moon) || !uses_rocky_map(type)
        || cloud_map || !surf_map || !surf_map->is_complete()
        || done || abort_load)
    {
        return;
    }

    try
    {
        std::unique_ptr<Map> clouds(new Map(this));
        if (clouds->generate_water_cloud_map(this))
        {
            cloud_map = clouds.release();
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << "Cloud generation failed for " << name << ": " << error.what() << std::endl;
    }
    generating_fic_texture = false;
    update_texture_color();
}

bool Map::generate_water_cloud_map(CelestialObject *cel)
{
    bool generated = false;
    if (render_saved_planet(cel, [this, &generated](CelestialObject* working)
        {
            generated = generate_water_cloud_map(working);
        })) return generated;
    // It was a humid autumn evening when I had the AI write this code... Indigenous People's Day 2026 (fuck Columbus),
    // and the doors to the house were open so the warm humid Phoenix air was permeating everything. I could hear rain
    // coming and going outside. So here I am testing the new exo-clouds, viewing from the surface of HD 40307 g, this
    // huge planet estimated by the algorithm to be a waterworld, and I'm speedboating around its huge ocean, zooming
    // under clouds and seeing the rain come and go on my screen, hanging out in the eye of a hurricane, and it's all
    // so fitting because the clouds and storms on my screen look exactly how the room feels.
    Planet *p = (Planet*)cel;
    // Legacy entry point also handles ice and non-water condensates. A liquid ocean
    // and water's triple-point pressure are not prerequisites for atmospheric clouds.
    const CloudClimate cloud_climate = CloudClimate::prepare(*p);
    if (!cloud_climate.valid || !cel->fictitious_map_height) return false;
    const CloudLayer reference = cloud_climate.at(1, 0, 0);
    const double storm_activity = reference.convection * std::min(1.0, reference.optical_depth / 3)
        * std::clamp(cloud_climate.rotation, 0.0, 1.0);

    // This private map is published only after completion. Keep surface caches
    // active while the cloud worker builds its replacement.
    // Weather follows simulation time; an explicit refresh advances its independent pattern.
    const double weather_time = std::isfinite(p->cloud_epoch) ? p->cloud_epoch : simnow;
    const std::int64_t weather_hour = static_cast<std::int64_t>(std::floor(weather_time / 3600));
    std::uint32_t planet_hash = 2166136261u;
    for (const char *c = cel->name; *c; ++c)
    {
        planet_hash ^= static_cast<unsigned char>(*c);
        planet_hash *= 16777619u;
    }
    std::seed_seq weather_seed
    {
        planet_hash,
        static_cast<std::uint32_t>(weather_hour),
        static_cast<std::uint32_t>(weather_hour >> 32),
        static_cast<std::uint32_t>(0x63a9d27bu), p->weather_revision
    };
    std::mt19937 cloud_rng(weather_seed);
    std::uniform_real_distribution<double> offset(0.0, 128.0);
    const double ox = offset(cloud_rng);
    const double oy = offset(cloud_rng);
    const double oz = offset(cloud_rng);

    struct CloudStorm
    {
        Point center;
        Point east;
        Point north;
        double radius;
        double cos_radius;
        double orientation;
        double twist;
        double bend;
        double width;
        bool compact;
    };
    std::vector<CloudStorm> storms;
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::uniform_int_distribution<int> system_count(7, 10);
    const int storm_count = static_cast<int>(std::round(system_count(cloud_rng) * storm_activity));
    const double system_size = std::clamp(1 / std::sqrt(cloud_climate.rotation + 0.15), 0.6, 2.5);
    const double rotation_sign = cel->sidereal_rotational_period < 0 ? -1.0 : 1.0;
    for (int i = 0; i < storm_count; ++i)
    {
        CloudStorm storm;
        storm.compact = (i % 4 == 0);
        storm.radius = storm.compact ? 0.08 + 0.05 * unit(cloud_rng) : 0.14 + 0.10 * unit(cloud_rng);
        storm.radius *= system_size;
        storm.cos_radius = cos(storm.radius);
        storm.orientation = 2.0 * _pi * unit(cloud_rng);
        const double hemisphere = (i % 2 == 0) ? 1.0 : -1.0;
        storm.twist = hemisphere * rotation_sign * (5.0 + 3.0 * unit(cloud_rng));
        storm.bend = 0.35 + 0.45 * unit(cloud_rng);
        storm.width = storm.compact ? 0.08 : 0.10 + 0.06 * unit(cloud_rng);

        // Keep systems apart so their outer wisps can merge without piling up cores.
        // These latitude ranges describe an artistic weather pattern, not a climate solver.
        for (int attempt = 0; attempt < 48; ++attempt)
        {
            const double lat = hemisphere * (storm.compact
                ? 0.20 + 0.32 * unit(cloud_rng) : 0.44 + 0.65 * unit(cloud_rng));
            const double lon = 2.0 * _pi * unit(cloud_rng);
            storm.center = Point(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat));
            storm.east = Point(-sin(lon), cos(lon), 0.0);
            storm.north = Point(-sin(lat) * cos(lon), -sin(lat) * sin(lon), cos(lat));
            bool overlaps = false;
            for (const CloudStorm& other : storms)
            {
                const double separation_cos = storm.center.x * other.center.x
                    + storm.center.y * other.center.y + storm.center.z * other.center.z;
                if (separation_cos > cos(0.88 * (storm.radius + other.radius)))
                {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps)
            {
                storms.push_back(storm);
                break;
            }
        }
    }

    image_height = cel->fictitious_map_height;
    image_width = image_height * 2;
    allocated = image_height * image_width;
    red_data = new unsigned char[allocated];
    green_data = new unsigned char[allocated];
    blue_data = new unsigned char[allocated];
    lat_scale = image_height / _pi;
    lon_scale = image_width / (2.0 * _pi);
    inv_lat_scale = 1.0 / lat_scale;
    inv_lon_scale = 1.0 / lon_scale;

    auto smooth = [](double low, double high, double value) -> double
    {
        const double t = std::clamp((value - low) / (high - low), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    };
    auto octaves_for = [this](double scale, int limit) -> int
    {
        // Stop the finest octave before its features fall below roughly two pixels.
        const double ratio = image_height / (2.0 * _pi * scale);
        return std::clamp(1 + (int)floor(log2(std::max(1.0, ratio))), 1, limit);
    };
    const int body_octaves = octaves_for(4.0, 5);
    const int detail_octaves = octaves_for(18.0, 4);
    const int wisp_octaves = octaves_for(36.0, 4);
    const int depth_octaves = octaves_for(2.6, 4);
    const int cell_octaves = octaves_for(30.0, 3);
    unsigned char minimum_opacity = 255;

    for (unsigned long y = 0; y < image_height; ++y)
    {
        if (done || abort_load)
        {
            return false;
        }
        const double theta = y * inv_lat_scale;
        const double ring_radius = sin(theta);
        const double nz = cos(theta);
        for (unsigned long x = 0; x < image_width; ++x)
        {
            const double phi = x * inv_lon_scale;
            const double nx = ring_radius * cos(phi);
            const double ny = ring_radius * sin(phi);
            const CloudLayer weather = cloud_climate.at(nx, ny, nz);
            const double coverage_shift = (weather.coverage - 0.65) * 0.18;
            const double optical_scale = std::clamp(weather.optical_depth / 6, 0.0, 4.0);

            double flow_x = nx;
            double flow_y = ny;
            double flow_z = nz;
            double storm_shape = 0.0;
            double storm_weight = 0.0;
            for (const CloudStorm& storm : storms)
            {
                const double axis_dot = std::clamp(nx * storm.center.x
                    + ny * storm.center.y + nz * storm.center.z, -1.0, 1.0);
                if (axis_dot <= storm.cos_radius)
                {
                    continue;
                }

                // Angular distance and a tangent basis work across the map seam and poles.
                const double angle = acos(axis_dot);
                const double radius = angle / storm.radius;
                const double envelope = 1.0 - smooth(0.72, 1.0, radius);
                const double east = nx * storm.east.x + ny * storm.east.y + nz * storm.east.z;
                const double north = nx * storm.north.x + ny * storm.north.y + nz * storm.north.z;
                const double tangent_scale = angle > 1.0e-8
                    ? angle / (sin(angle) * storm.radius) : 1.0 / storm.radius;
                const double winding = storm.twist * (1.0 - radius) * (1.0 - radius);
                const double turn_cos = cos(winding);
                const double turn_sin = sin(winding);
                const double turned_east = turn_cos * east - turn_sin * north;
                const double turned_north = turn_sin * east + turn_cos * north;
                const double orientation_cos = cos(storm.orientation);
                const double orientation_sin = sin(storm.orientation);
                const double u = tangent_scale * (orientation_cos * turned_east - orientation_sin * turned_north);
                const double v = tangent_scale * (orientation_sin * turned_east + orientation_cos * turned_north);

                // Pull the underlying noise around the same vortex as its cloud bands.
                // Both displacement and its slope fade out at the system boundary.
                flow_x += envelope * (axis_dot * storm.center.x
                    + turned_east * storm.east.x + turned_north * storm.north.x - nx);
                flow_y += envelope * (axis_dot * storm.center.y
                    + turned_east * storm.east.y + turned_north * storm.north.y - ny);
                flow_z += envelope * (axis_dot * storm.center.z
                    + turned_east * storm.east.z + turned_north * storm.north.z - nz);

                const double front_distance = u - storm.bend * (v * v - 0.15);
                double bands = 1.0 - smooth(storm.width * 0.5, storm.width * 1.8, fabs(front_distance));
                double head;
                if (storm.compact)
                {
                    // Two wound arms and a small clear eye within a cloud shield.
                    const double eye = smooth(0.035, 0.11, radius);
                    head = 0.85 * exp(-radius * radius / 0.075);
                    bands = std::max(bands, head) * eye;
                }
                else
                {
                    // A broad cloud head feeds into one long curved frontal tail.
                    bands *= smooth(-0.40, -0.05, v);
                    const double head_u = (u + 0.10) / 0.30;
                    const double head_v = (v + 0.18) / 0.43;
                    head = exp(-head_u * head_u - head_v * head_v);
                    bands = std::max(bands, head);
                }
                storm_shape = std::max(storm_shape, envelope * bands);
                storm_weight = std::max(storm_weight, envelope);
            }

            // All fields live in 3D, so longitude wraps and polar samples converge.
            const double warp_x = fBm(flow_x * 2.0 + ox, flow_y * 2.0 + oy, flow_z * 2.0 + oz, 3, 2.0, 0.5) - 0.5;
            const double warp_y = fBm(flow_x * 2.0 + ox + 37.1, flow_y * 2.0 + oy + 11.7,
                flow_z * 2.0 + oz + 53.3, 3, 2.0, 0.5) - 0.5;
            const double warp_z = fBm(flow_x * 2.0 + ox + 73.9, flow_y * 2.0 + oy + 61.2,
                flow_z * 2.0 + oz + 19.4, 3, 2.0, 0.5) - 0.5;
            const double wx = flow_x + 0.35 * warp_x;
            const double wy = flow_y + 0.35 * warp_y;
            const double wz = flow_z + 0.35 * warp_z;
            const double broad = fBm(wx * 4.0 + ox, wy * 4.0 + oy, wz * 4.0 + oz,
                body_octaves, 2.0, 0.5);
            const double detail = fBm(wx * 18.0 + ox + 17.2, wy * 18.0 + oy + 49.6,
                wz * 18.0 + oz + 31.8, detail_octaves, 2.0, 0.5);

            // Unequal scales stretch fine noise into filaments, with a soft fringe
            // around broad cloud patches and along the wound fronts.
            const double filament = fBm(wx * 9.0 + ox + 81.3, wy * 9.0 + oy + 24.5,
                wz * 36.0 + oz + 67.9, wisp_octaves, 2.0, 0.5);
            const double body = smooth(0.48, 0.57, broad + coverage_shift + 0.22 * (detail - 0.5));
            const double fringe = smooth(0.42, 0.50, broad + coverage_shift) * smooth(0.49, 0.60, filament);
            const double organized = weather.convection * storm_weight * smooth(0.12, 0.80,
                storm_shape + 0.30 * (detail - 0.5) + 0.16 * (filament - 0.5));

            // Thickness varies independently of the cloud footprint. Sample the same
            // wound coordinates so variations follow the fronts instead of cutting across them.
            const double column = smooth(0.32, 0.68,
                fBm(wx * 2.6 + ox + 43.7, wy * 2.6 + oy + 91.1, wz * 2.6 + oz + 7.9,
                    depth_octaves, 2.0, 0.5));
            const double cells = smooth(0.34, 0.66,
                fBm(wx * 30.0 + ox + 29.3, wy * 30.0 + oy + 5.7, wz * 30.0 + oz + 113.2,
                    cell_octaves, 2.0, 0.5));
            const double body_depth = (0.55 + 3.80 * column) * (0.55 + 0.80 * cells);
            const double wisp_depth = (0.12 + 0.65 * column) * (0.80 + 0.40 * cells);
            const double storm_depth = (1.20 + 3.20 * column + 1.50 * storm_shape) * (0.70 + 0.60 * cells);

            // Convert dimensionless optical depth to opacity. Fractional coverage keeps
            // feathered edges soft even when the interior of a cloud becomes opaque.
            const double body_opacity = body * (1.0 - exp(-body_depth * optical_scale));
            const double wisp_opacity = 0.65 * fringe * (1.0 - exp(-wisp_depth * optical_scale));
            const double storm_opacity = organized * (1.0 - exp(-storm_depth * optical_scale));
            const double background_opacity = std::max(body_opacity, wisp_opacity) * (1.0 - 0.80 * storm_weight);
            const double deck = smooth(0.80, 0.98, weather.coverage) * (1 - exp(-0.35 * weather.optical_depth))
                * (0.85 + 0.15 * column);
            const double opacity = std::clamp(std::max({background_opacity, storm_opacity, deck}), 0.0, 1.0);
            // Grayscale is premultiplied white: the existing map compositor also reads it as alpha.
            const unsigned char brightness = (unsigned char)(255.0 * opacity + 0.5);
            minimum_opacity = std::min(minimum_opacity, brightness);
            const unsigned long idx = y * image_width + x;
            red_data[idx] = brightness;
            green_data[idx] = brightness;
            blue_data[idx] = brightness;
        }
    }

    // A transparency-capable texture can still form a globally obscuring deck.
    // Require every pixel to reach 70% opacity; clear gaps retain patchy blending.
    p->transparent_clouds = minimum_opacity < opaque_cloud_floor;
    p->overcast = !p->transparent_clouds;
    procedurally_generated = true;
    touch_gen();
    cached_cloud_gaps = p->transparent_clouds;
    cloud_gap_generation = gen;
    return true;
}

void Map::generate_stellar_map(CelestialObject *cel)
{
    // Physical color calibration is fixed for this texture, independent of the view.
    const double color_correction = bv_correction;
    assert(cel->typeclass() == class_star);
    if (stellar_regime(cel) == regime_substellar)
    {
        const BrownWeather weather(static_cast<Star*>(cel));
        const unsigned long height = std::max(2UL, static_cast<unsigned long>(cel->fictitious_map_height));
        const unsigned long width = height*2, count = width*height;
        auto red = std::make_unique<unsigned char[]>(count);
        auto green = std::make_unique<unsigned char[]>(count);
        auto blue = std::make_unique<unsigned char[]>(count);
        std::vector<Color> pixels(count);
        double peak = 0;
        for (unsigned long row = 0; row < height; ++row)
        {
            const double latitude = _pi/2 - _pi*row/(height-1);
            for (unsigned long column = 0; column < width; ++column)
            {
                Color& pixel = pixels[row*width+column];
                pixel = brown_weather_color(weather, latitude, 2*_pi*column/width);
                peak = std::max({peak, pixel.red, pixel.green, pixel.blue});
            }
        }
        const double scale = 255/peak;
        for (unsigned long i = 0; i < count; ++i)
        {
            red[i] = std::clamp(std::lround(pixels[i].red*scale), 0L, 255L);
            green[i] = std::clamp(std::lround(pixels[i].green*scale), 0L, 255L);
            blue[i] = std::clamp(std::lround(pixels[i].blue*scale), 0L, 255L);
        }
        std::lock_guard<std::mutex> guard(mtx);
        delete[] red_data;
        delete[] green_data;
        delete[] blue_data;
        red_data = red.release(); green_data = green.release(); blue_data = blue.release();
        image_height = height; image_width = width; allocated = count;
        lat_scale = height/_pi; lon_scale = width/(2*_pi);
        inv_lat_scale = 1/lat_scale; inv_lon_scale = 1/lon_scale;
        procedurally_generated = true;
        touch_gen();
        return;
    }
    double T_eff, mass_solar, f_obl, radius_m, mass_g, surface_g, logg_cgs, p_rot_days, tau_conv_days, rossby, activity, spot_dT,
        scale_height, d_granule, granule_correction, cells_across, gran_scale, gran_nyquist, gran_amp, gran_dT, spot_base_deg, net_scale, plage_gain,
        net_gain;
    const double atomic_mass_unit = 1.66053906660e-27;                  // kg
    struct Spot
    {
        Point axis, along, across;
        double cutoff;
        SunspotProfile profile;
    };
    std::vector<Spot> spots;
    bool fully_convective, convective_envelope, spotted, granulated, polar_regime, has_faculae;
    Star *star = static_cast<Star*>(cel);
    Color wd_linear;
    const bool has_wd_color = star->resolve_wd_color(wd_linear);
    Color reference_color;
    bool use_atmosphere_color = has_wd_color;
    int num_groups;
    Map *fac = nullptr;
    
    try
    {
        cel->randomize();

        std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
        std::lock_guard<std::mutex> lock(mtx);
        generating_fic_texture = true;

        image_height = cel->fictitious_map_height;
        image_width = image_height * 2;
        allocated = image_height * image_width;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];
        lat_scale = (double)image_height / _pi;
        lon_scale = (double)image_width / (_pi * 2);
        inv_lat_scale = 1.0 / lat_scale;
        inv_lon_scale = 1.0 / lon_scale;
        std::cout << "Allocated " << allocated << " pixels for fictitious stellar map." << std::endl;

        stellar_regime_t regime = stellar_regime(cel);
        T_eff = star->thermal_reference_temperature();
        if (star->is_mira_variable() && star->mira_pulsation.is_object())
            T_eff = star->mira_pulsation.value("mean_temperature_K", T_eff);
        if (!(T_eff > 0) || isnan(T_eff) || isinf(T_eff)) T_eff = sun_temp;

        mass_solar = cel->mass / solar_mass;
        fully_convective = (mass_solar > 0 && mass_solar < 0.35);
        convective_envelope = (T_eff < 7000.0);
        spotted = (regime == regime_stellar) && convective_envelope;

        radius_m = (regime == regime_degenerate) ? Star::degenerate_radius(cel->mass)
                                                        : cel->volumetric_mean_radius;
        if (!(radius_m > 0)) radius_m = solar_radius;
        mass_g = (cel->mass > 0) ? cel->mass : solar_mass;
        surface_g = G * mass_g / (radius_m * radius_m);
        logg_cgs = log10(fmax(1e-6, surface_g) * 100.0);

        p_rot_days = cel->sidereal_rotational_period / oneday;
        tau_conv_days = 12.0 * pow(fmax(3000.0, fmin(7000.0, T_eff)) / sun_temp, -2.5);
        rossby = (p_rot_days > 0) ? (p_rot_days / tau_conv_days)
                                        : ((logg_cgs < 3.5) ? cel->cel_frand(2.5, 9.0) : cel->cel_frand(0.4, 3.0));
        activity = fmin(1.0, 0.35 / fmax(0.05, rossby));
        spot_dT = fmax(150.0, fmin(0.541 * T_eff - 1323.0, 0.45 * T_eff));
        f_obl = cel->effective_oblateness();

        scale_height = kB * T_eff / (1.3 * atomic_mass_unit * surface_g);
        d_granule = 10.0 * scale_height;

        granule_correction = 8;

        if (d_granule > 0.5 * radius_m) d_granule = 0.5 * radius_m;
        cells_across = 2.0 * radius_m / fmax(1.0, d_granule) * granule_correction;

        granulated = (regime == regime_stellar) && convective_envelope;
        gran_scale = cells_across / _pi;
        gran_nyquist = (double)image_width / (6.0 * _pi) * granule_correction;
        gran_amp = 1.0;
        if (gran_scale > gran_nyquist)
        {
            gran_amp = fmax(0.25, gran_nyquist / gran_scale);
            gran_scale = gran_nyquist;
        }

        gran_dT = granulated
            ? T_eff * 0.035 * sqrt(fmax(0.5, fmin(1.8, T_eff / sun_temp))) * gran_amp : 0.0;

        spot_base_deg = 0.35 + 7.0 * activity;
        num_groups = spotted ? (int)(activity * 7.0 + cel->cel_frand(0.8, 1.5)) : 0;
        polar_regime = (rossby < 0.12);
        std::mt19937_64 detail_random(cel->rnd_seed ^ 0x6734c2eaU);
        const auto detail = [&]() { return double(detail_random() >> 11) * 0x1.0p-53; };

        for (int gi = 0; gi < num_groups; gi++)
        {
            if (done || abort_load) { generating_fic_texture = false; return; }
            double glat;
            if (polar_regime && cel->cel_frand(0, 1) < 0.55)
                glat = (cel->cel_frand(0, 1) < 0.5 ? 1 : -1) * cel->cel_frand(fiftyseventh * 55, half_pi);
            else if (fully_convective)
                glat = asin(cel->cel_frand(-1, 1));                          // uniform in area, not in latitude
            else
                glat = (cel->cel_frand(0, 1) < 0.5 ? 1 : -1) * cel->cel_frand(fiftyseventh * 5, fiftyseventh * 35);

            double glon = cel->cel_frand(0, _pi * 2);
            double spread = fiftyseventh * spot_base_deg * cel->cel_frand(2.0, 5.0);
            int members = 2 + (cel->cel_rand() % 4);

            for (int mi = 0; mi < members; mi++)
            {
                // A group is much wider than it is tall: the spread in longitude dominates.
                double slat = fmax(-half_pi, fmin(half_pi, glat + cel->cel_frand(-0.4, 0.4) * spread));
                double slon = glon + cel->cel_frand(-1.0, 1.0) * spread * 2.2 / fmax(0.25, cos(glat));
                double cos_slat = cos(slat);

                // The head of the group is the main spot; the rest are subordinate to it.
                const double radius = fiftyseventh * spot_base_deg * (mi == 0 ? cel->cel_frand(0.8, 1.6) : cel->cel_frand(0.25, 0.7));
                const Point axis(cos_slat*cos(slon), cos_slat*sin(slon), sin(slat));
                const Point east(-sin(slon), cos(slon), 0);
                const Point north(-sin(slat)*cos(slon), -sin(slat)*sin(slon), cos_slat);
                const double tilt = _pi * detail(), aspect = .74 + .25 * detail();
                const Point along = (east*cos(tilt) + north*sin(tilt)) * (1 / sin(radius));
                const Point across = (north*cos(tilt) - east*sin(tilt)) * (1 / (sin(radius)*aspect));
                const double pixel_size = _pi / (radius * aspect * image_height);
                const SunspotProfile profile{2*_pi*detail(), .40 + .17*detail(), .11 + .16*detail(), .23*(detail() - .5),
                    pixel_size, std::clamp(int(1.5 / pixel_size), 8, 80),
                    mi != 0 && (pixel_size > .18 || detail() < .48), mi == 0 && detail() < .42};
                spots.push_back({axis, along, across, cos(radius*2.35), profile});
            }
        }

        has_faculae = spotted && (activity > 0.02);
        if (has_faculae && !cel->night_map)
        {
            fac = new Map(cel);
            fac->image_height = image_height;
            fac->image_width = image_width;
            fac->allocated = allocated;
            fac->red_data = new unsigned char[allocated];
            fac->green_data = new unsigned char[allocated];
            fac->blue_data = new unsigned char[allocated];
            fac->lat_scale = lat_scale;
            fac->lon_scale = lon_scale;
            fac->inv_lat_scale = inv_lat_scale;
            fac->inv_lon_scale = inv_lon_scale;
            cel->night_map = fac;
        }
        net_scale = fmax(0.7, gran_scale / 20.0);
        plage_gain = fmin(0.55, 0.20 + 0.5 * activity);           // excess over the photosphere
        net_gain = fmin(0.30, 0.08 + 0.35 * activity);

        if (has_wd_color) reference_color = wd_linear;
        else if (stellar_reference_color(star, reference_color))
        {
            use_atmosphere_color = true;
            reference_color = m_dwarf_linear_color(T_eff);
        }
        else
        {
            reference_color = Color::color_from_magnitude_indices(
                0, cel->BV_color, cel->BV_color, default_brightness, color_correction);
            reference_color.normalize(1);
        }
    }
    catch (...)
    {
        generating_fic_texture = false;
        return;
    }

    double theta, phi, sin_theta, nx, ny, nz;
    const double visible_planck_temperature = Planck * speed_of_light / (V_band * kB);
    const double red_planck_temperature = Planck * speed_of_light / (R_band * kB);
    const double blue_planck_temperature = Planck * speed_of_light / (B_band * kB);
    const auto optical_ratios = [&](double kelvin)
    {
        const double visual = expm1(visible_planck_temperature / kelvin);
        return Color(visual / expm1(red_planck_temperature / kelvin), 1,
            visual / expm1(blue_planck_temperature / kelvin));
    };
    const Color reference_ratios = optical_ratios(fmax(1000, T_eff));
    const double reference_luminance = reference_color.luminance();
    const auto photosphere_color = [&](double kelvin)
    {
        // Take the local change in each band relative to the star's reference
        // spectrum. Luminance enters separately through the intensity model.
        const Color ratios = optical_ratios(kelvin);
        Color color(reference_color.red * ratios.red / reference_ratios.red,
            reference_color.green, reference_color.blue * ratios.blue / reference_ratios.blue);
        const double scale = reference_luminance / color.luminance();
        return Color(color.red * scale, color.green * scale, color.blue * scale);
    };
    unsigned int x, y, idx;

    for (y = 0; y < image_height; ++y)
    {
        theta = ((double)y / image_height) * _pi;            // 0 at the north pole, Pi at the south pole
        sin_theta = sin(theta);
        
        const double latitude_temperature = fmax(1000, Star::gravity_darkened_temperature(T_eff, f_obl, sin_theta * sin_theta));
        const Color latitude_color = photosphere_color(latitude_temperature);

        for (x = 0; x < image_width; ++x)
        {
            phi = ((double)x / image_width) * _pi * 2.0;
            nx = sin_theta * cos(phi);
            ny = sin_theta * sin(phi);
            nz = cos(theta);

            idx = y * image_width + x;
            if (idx >= allocated) break;

            double quiet_temperature = latitude_temperature;
            if (gran_dT > 0)
            {
                const double cell = ridged_fBm(nx * gran_scale, ny * gran_scale, nz * gran_scale, 3, 2.1, 0.5);
                quiet_temperature -= gran_dT * (1.0 - cell);
            }
            quiet_temperature = fmax(1000, quiet_temperature);

            double plage = 0;
            double deficit = 0;
            for (const auto& spot : spots)
            {
                if (nx*spot.axis.x + ny*spot.axis.y + nz*spot.axis.z <= spot.cutoff) continue;
                const double along = nx*spot.along.x + ny*spot.along.y + nz*spot.along.z;
                const double across = nx*spot.across.x + ny*spot.across.y + nz*spot.across.z;
                const double radius = sqrt(along*along + across*across);
                deficit = fmax(deficit, spot.profile.deficit(along, across, radius));
                if (fac && !spot.profile.pore && radius > 1 && radius < 2.3)
                {
                    const double edge = (2.3 - radius) / 1.3;
                    plage = fmax(plage, edge*edge);
                }
            }

            const double T_local = fmax(1000, quiet_temperature - spot_dT * deficit);
            double lum = pow(quiet_temperature / T_eff, 1.6);
            if (T_local < quiet_temperature)
            {
                // Visible continuum contrast for a cool spot relative to nearby quiet photosphere.
                lum *= expm1(visible_planck_temperature / quiet_temperature) / expm1(visible_planck_temperature / T_local);
            }
            const Color local_color = T_local == latitude_temperature ? latitude_color : photosphere_color(T_local);
            // Fit bright pixels to the display range with a shared scale so their hue survives.
            lum = fmin(lum, 1.0 / std::max({local_color.red, local_color.green, local_color.blue}));
            const RGB3 rgb = use_atmosphere_color
                ? wd_srgb_from_linear(Color(local_color.red * lum, local_color.green * lum, local_color.blue * lum))
                : Color::rgb_from_color(local_color, lum, 1.0 / default_gamma, false);

            red_data[idx]   = rgb.r;
            green_data[idx] = rgb.g;
            blue_data[idx]  = rgb.b;

            if (fac)
            {
                double net = ridged_fBm(nx * net_scale + 13.7, ny * net_scale + 4.1, nz * net_scale + 29.3,
                    2, 2.0, 0.5);
                net = fmax(0.0, (net - 0.72) / 0.28);               // keep only the ridges

                const double excess = fmin(1.0, plage_gain * plage + net_gain * net) * (1 - deficit);
                fac->red_data[idx]   = (unsigned char)fmin(255.0, rgb.r * excess);
                fac->green_data[idx] = (unsigned char)fmin(255.0, rgb.g * excess);
                fac->blue_data[idx]  = (unsigned char)fmin(255.0, rgb.b * excess);
            }
        }
    }

    if (use_atmosphere_color && !has_wd_color)
    {
        unsigned char peak = 0;
        for (unsigned long i = 0; i < allocated; ++i)
            peak = std::max({peak, red_data[i], green_data[i], blue_data[i]});
        if (peak > 0)
        {
            const double scale = 255.0/peak;
            for (unsigned long i = 0; i < allocated; ++i)
            {
                red_data[i] = std::min(255L, std::lround(red_data[i]*scale));
                green_data[i] = std::min(255L, std::lround(green_data[i]*scale));
                blue_data[i] = std::min(255L, std::lround(blue_data[i]*scale));
            }
        }
    }
    generating_fic_texture = false;
    if (fac) fac->touch_gen();
    procedurally_generated = true;
    touch_gen();
}

void alienorum::Map::generate_ring_map(CelestialObject *cel, int res, double rir, double mo, Map *xmap)
{
    assert(cel);
    cel_obj_class cls = cel->typeclass();
    assert(cls == class_planet);

    try
    {
        cel->ring_map = this;
        if (xmap) cel->ringx_map = xmap;
        else xmap = cel->ringx_map;

        assert(xmap);
        procedurally_generated = xmap->procedurally_generated = true;
        cel->randomize();

        std::this_thread::sleep_for(std::chrono::milliseconds((int)frand(13,29)));
        mtx.lock();
        generating_fic_texture = true;

        xmap->image_height = image_height = 29;             // TODO: Decrease this for release.
        xmap->image_width = image_width = res;
        xmap->allocated = allocated = image_height * image_width;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];
        xmap->red_data = new unsigned char[allocated];
        xmap->green_data = new unsigned char[allocated];
        xmap->blue_data = new unsigned char[allocated];
        xmap->lat_scale = lat_scale = (double)image_height / _pi;
        xmap->lon_scale = lon_scale = (double)image_width / (_pi * 2);
        xmap->inv_lat_scale = inv_lat_scale = 1.0 / lat_scale;
        xmap->inv_lon_scale = inv_lon_scale = 1.0 / lon_scale;
        std::cout << "Allocated " << allocated << " pixels for fictitious ring map." << std::endl;
    }
    catch (...)
    {
        generating_fic_texture = false;
        mtx.unlock();
        return;
    }
    mtx.unlock();
    generating_fic_texture = false;

    RGB3 rgb, xrgb;
    unsigned long x, y, idx;
    int inx = rir * image_width;

    double red = cel->cel_frand(15, 60), dred = 0, oe = 1, doe = 0;
    const double redstep = 0.1, oestep = 0.00666;

    double inv_img_wid = 1.0 / image_width;
    for (x=0; x<image_width; x++)
    {
        if (done || abort_load) { generating_fic_texture = false; return; }
        double fx = inv_img_wid * x;

        // keep colors pale like Saturn, just change redness
        rgb.r = 250;
        rgb.g = 250 - 0.5*red;
        rgb.b = 240 - red;
        // Columns inside the gap must have a negative offset even with unsigned indices.
        double sigma = sigmoid((static_cast<double>(x) - inx) * 0.05);
        xrgb.r = xrgb.g = xrgb.b = (sigma >= 0.05)
            ? (255 - (255.0 * mo
                * sigma                                 // inner bound
                * pow(1.0-fx, 0.1)                      // taper outer bound
                * pow(cel->cel_frand(0.4,0.6), oe)      // detail
              ))
            : 255;
        // std::cout << cel->name << " ring generate " << x << "/" << image_width << " σ=" << sigma << " xrgb=" << (int)(xrgb.g) << std::endl;

        // wandering drunkard on color
        red += dred;
        dred += cel->cel_frand(-redstep,redstep);
        if (red < 0) { red = 0; dred = fabs(dred); }
        else if (red > 215) dred = -fabs(dred);
        dred *= 0.97;

        // wandering drunkard on opacity exponent
        oe *= (1.0 + doe);
        doe += cel->cel_frand(-oestep, oestep);
        if (oe < 0.3) { oe = 0.3; doe = fabs(doe); }
        if (oe > 3) doe = -fabs(doe);
        doe *= 0.97;

        for (y=0; y<image_height; y++)
        {
            idx = x + y * image_width;
            red_data[idx] = rgb.r;
            green_data[idx] = rgb.g;
            blue_data[idx] = rgb.b;
            xmap->red_data[idx] = xrgb.r;
            xmap->green_data[idx] = xrgb.g;
            xmap->blue_data[idx] = xrgb.b;
        }
    }

    generating_fic_texture = false;
    procedurally_generated = true;
    touch_gen();
    xmap->touch_gen();
}

void alienorum::Map::_map_resample_bump_regen_rocky(CelestialObject *cel)
{
    if (render_saved_planet(cel, [this](CelestialObject* working) { _map_resample_bump_regen_rocky(working); })) return;
    surface_materials.clear();
    unsigned char *lred = red_data, *lgreen = green_data, *lblue = blue_data;
    red_data = green_data = blue_data = nullptr;
    if (lred  ) delete[] lred;
    if (lgreen) delete[] lgreen;
    if (lblue ) delete[] lblue;
    resample_bump_data(cel->fictitious_map_height);
    if (cel->type == lavaworld)
    {
        generate_lava_map(cel);
        if (!cel->night_map)
        {
            cel->night_map = new Map(cel);
        }
        cel->night_map->generate_lava_map(cel, true);
    }
    else
    {
        generate_rocky_map(cel);
        if (cel->night_map && !cel->has_real_maps && cel->typeclass() != class_star)
        {
            delete cel->night_map;
            cel->night_map = nullptr;
        }
    }
}

void alienorum::Map::mark_for_map_regen(CelestialObject *cel, bool discard_bump)
{
    if (abort_load.load()) return;
    if (discard_bump)
    {
        calibrated_bump.clear();
        flat_bump_source.clear();
    }
    if (discard_bump && bump_data)
    {
        double *old_bump = bump_data;
        bump_data = nullptr;
        delete[] old_bump;
    }

    if (this == cel->surf_map && bump_data && uses_rocky_map(cel->type))
    {
        gen = 0;
        mcel = cel;
        spawn_texture_task([map = this, cel]() { map->_map_resample_bump_regen_rocky(cel); });
    }
    else
    {
        bool go_ahead = false;
        if (cel->surf_map == this)
        {
            cel->surf_map = nullptr;
            go_ahead = true;
        }
        else if (cel->cloud_map == this)
        {
            cel->cloud_map = nullptr;
            go_ahead = true;
        }
        else if (cel->night_map == this)
        {
            cel->night_map = nullptr;
            go_ahead = true;
        }

        if (go_ahead)
        {
            delete this; return;            // CAREFUL!!!!! See: https://isocpp.org/wiki/faq/freestore-mgmt#delete-this
        }
    }
}

double alienorum::CelestialObject::density() const
{
    if (!volumetric_mean_radius || !mass) return 0;
    return mass / sphere_volume(volumetric_mean_radius) * 1e-6;
}

double alienorum::CelestialObject::Hill_sphere_radius()
{
    if (!orbit || !orbit->center) return 0.0;
    if (orbit->eccentricity < 0.0 || orbit->eccentricity >= 1.0) return 0.0;
    return orbit->semimajor_axis * (1.0 - orbit->eccentricity) * std::cbrt(mass / (3.0 * orbit->center->mass));
}

double alienorum::CelestialObject::Roche_limit(const CelestialObject* orbiter) const
{
    double primary_density = density(), orbiter_density = orbiter ? orbiter->density() : 3.35;          // Default = lunar density
    if (primary_density <= 0.0 || orbiter_density <= 0.0) return 0.0;

    // Multiplier constant changes based on rigidity
    bool is_fluid = orbiter && (orbiter->type == waterworld || orbiter->type == hycean
        || uses_gaseous_map(orbiter->type) || orbiter->type == star);
    double constant = is_fluid ? 2.44 : std::cbrt(2.0);

    return constant * volumetric_mean_radius * std::cbrt(primary_density / orbiter_density);
}

double alienorum::sample_orbit_inclination(const CelestialObject& object, double angle, double sense)
{
    const auto* orbit = object.orbit;
    const auto* parent = orbit ? orbit->center : nullptr;
    switch (object.typeclass())
    {
        case class_moon:
        {
            const double roche = parent ? parent->Roche_limit(&object) : 0;
            const double tidal_alignment = roche > 0 ? std::clamp((orbit->semimajor_axis / roche - 1) / 10, 0.0, 1.0) : 1;
            const double inclination = std::pow(angle, 4) * .2 * half_pi * tidal_alignment;
            return sense < .03 ? _pi - inclination : inclination;
        }
        case class_satellite:
            return (angle + (sense < .1 ? 1 : 0)) * half_pi;
        case class_planet:
            // A phenomenological model based on the cool/hot host split in
            // Albrecht et al. (2012), ApJ 757:18. Their angles are projected.
            if (object.type == hot_jupiter && parent && parent->typeclass() == class_star
                && (static_cast<const Star*>(parent)->estimate_temperature() >= 6250 || sense < .1))
                return std::acos(1 - 2 * angle);
            return std::pow(angle, 4) * 6 * fiftyseventh;
        default:
            return std::acos(1 - 2 * angle);
    }
}

bool append_cel(CelestialObject *cel)
{
    if (!cel || (cel->seqno >= 0 && cel->seqno < ncelobjs && cels[cel->seqno] == cel)) return false;
    if (ncelobjs >= MAX_CELOBJS-1)
    {
        static bool complained = false;
        if (!complained)
        {
            std::cerr << "Object limit (" << MAX_CELOBJS << ") reached; no more can be added." << std::endl;
            complained = true;
        }
        return false;
    }

    cel->origname = cel->name;
    if (cel->orbit && cel->orbit->center) cel->origcenname = cel->orbit->center->name;

    if (first_sat < 0 && cel->typeclass() == class_satellite) first_sat = ncelobjs;
    lsyscache.clear();

    cels[ncelobjs] = cel;
    cel->seqno = ncelobjs;
    ncelobjs++;
    cels[ncelobjs] = 0;
    invalidate_frame_objects();
    if (cel->alert_rise || cel->alert_set) invalidate_horizon_alerts();
    cel->drawnx = cel->drawnxmin = cel->drawnxmax
        = cel->drawny = cel->drawnymin = cel->drawnymax = -1e9;
    if (cel->typeclass() == class_planet) static_cast<Planet*>(cel)->sync_host_statistics();
    return true;
}

Point to_viewer_plane(Point pt, int sign)
{
    pt = rotate3D(pt, center, here.equatorial_plane.v, here.equatorial_plane.a*sign);
    return pt;
}

OsculatingElement *alienorum::OsculatingElement::read_from_file(std::string filename, uint64_t *elements_read)
{
    if (elements_read) *elements_read = 0;
    std::ifstream input(filename);
    if (!input) return nullptr;
    std::vector<OsculatingElement> samples;
    long int i = -1;
    std::string line;
    bool reading = false;
    char *variable;
    while (std::getline(input, line))
    {
        char* buffer = line.data();
        if (strstr(buffer, "$$SOE")) reading = true;
        else if (strstr(buffer, "$$EOE")) break;
        else if (reading)
        {
            if (buffer[0] >= '0' && buffer[0] <= '9')
            {
                samples.emplace_back();
                i++;
                samples[i].epoch = atof(buffer);
            }
            else if (i >= 0)
            {
                if ((variable = strstr(buffer, "EC="))) samples[i].eccentricity = atof(&variable[3]);
                if ((variable = strstr(buffer, "IN="))) samples[i].inclination = atof(&variable[3]) * fiftyseventh;
                if ((variable = strstr(buffer, "OM="))) samples[i].ascending_node = atof(&variable[3]) * fiftyseventh;
                if ((variable = strstr(buffer, "W ="))) samples[i].arg_perifocus = atof(&variable[3]) * fiftyseventh;
                if ((variable = strstr(buffer, "Tp="))) samples[i].T_periapsis = atof(&variable[3]);
                if ((variable = strstr(buffer, "MA="))) samples[i].mean_anomaly = atof(&variable[3]) * fiftyseventh;
                if ((variable = strstr(buffer, "A ="))) samples[i].semimajor_axis = atof(&variable[3]) * 1000;
                if ((variable = strstr(buffer, "PR="))) samples[i].period = atof(&variable[3]);
            }
        }
    }

    if (input.bad() || samples.empty()) return nullptr;
    for (size_t j = 1; j < samples.size(); ++j)
    {
        if (!(samples[j].epoch > samples[j - 1].epoch)) return nullptr;
    }
    auto result = std::make_unique<OsculatingElement[]>(samples.size());
    std::copy(samples.begin(), samples.end(), result.get());
    if (elements_read) *elements_read = samples.size();
    return result.release();
}

alienorum::Locale::Locale(json fj)
{
    // Not using a try block because if the JSON is not valid, we want to prevent object creation.
    fj["name"].get_to(name);
    fj["latitude"].get_to(lat);
    fj["longitude"].get_to(lon);

    // Optional parameters do get a try block.
    try
    {
        std::string tzstr;
        fj["timezone"].get_to(tzstr);
        const char* tzcstr = tzstr.c_str();

        const char* plusminus = strchr(tzcstr, '+');
        if (!plusminus) plusminus = strchr(tzcstr, '-');
        if (!plusminus) throw 0xbadda7a;

        int sign = (*plusminus == '-') ? -1 : 1;

        int hours = atoi(&plusminus[1]);
        const char* colon = strchr(plusminus, ':');
        if (!colon) throw 0xbadda7a;

        int minutes = atoi(&colon[1]);

        tz = (60 * minutes + 3600 * hours) * sign;

        if (strchr(tzcstr, 'D')) dst_rule = dst_us_ca;
        else if (strchr(tzcstr, 'E')) dst_rule = dst_eu_uk;
        else if (strchr(tzcstr, 'A')) dst_rule = dst_au;
        else if (strchr(tzcstr, 'Z')) dst_rule = dst_nz;
        else dst_rule = dst_none;
    }
    catch (...)
    {
        ;
    }
}

// TODO: also scale up if partial atmosphere.
void alienorum::AtmosphereComposition::enforce_integrity()
{
    // A negative portion is not a thin atmosphere but a nonsensical one, and it hides itself in
    // the sum below: a negative and a positive can total exactly 1 while neither can exist. Floor
    // them before anything is measured, so the normalization works on quantities that are real.
    if (H2_portion   < 0) H2_portion   = 0;
    if (He_portion   < 0) He_portion   = 0;
    if (N2_portion   < 0) N2_portion   = 0;
    if (O2_portion   < 0) O2_portion   = 0;
    if (O3_portion   < 0) O3_portion   = 0;
    if (CO2_portion  < 0) CO2_portion  = 0;
    if (CH4_portion  < 0) CH4_portion  = 0;
    if (SO2_portion  < 0) SO2_portion  = 0;
    if (H2O_portion  < 0) H2O_portion  = 0;
    if (H2S_portion  < 0) H2S_portion  = 0;
    if (HCN_portion  < 0) HCN_portion  = 0;
    if (NH3_portion  < 0) NH3_portion  = 0;
    if (C2H6_portion < 0) C2H6_portion = 0;
    if (N2O_portion  < 0) N2O_portion  = 0;
    if (CO_portion   < 0) CO_portion   = 0;
    if (Ar_portion   < 0) Ar_portion   = 0;

    double total = H2_portion + He_portion + N2_portion + O2_portion + O3_portion
        + CO2_portion + CH4_portion + SO2_portion + H2O_portion + H2S_portion
        + HCN_portion + NH3_portion + C2H6_portion + N2O_portion
        + CO_portion + Ar_portion;
    
    if (total > 1)
    {
        double multiplier = 1.0 / total;
        H2_portion *= multiplier;
        He_portion *= multiplier;
        N2_portion *= multiplier;
        O2_portion *= multiplier;
        O3_portion *= multiplier;
        CO2_portion *= multiplier;
        CH4_portion *= multiplier;
        SO2_portion *= multiplier;
        H2O_portion *= multiplier;
        H2S_portion *= multiplier;
        HCN_portion *= multiplier;
        NH3_portion *= multiplier;
        C2H6_portion *= multiplier;
        N2O_portion *= multiplier;
        CO_portion *= multiplier;
        Ar_portion *= multiplier;
    }
}

double alienorum::AtmosphereComposition::mean_molar_mass()
{
    const double earth_air = 0.0289644;
    double total = H2_portion + He_portion + N2_portion + O2_portion + O3_portion
        + CO2_portion + CH4_portion + SO2_portion + H2O_portion + H2S_portion
        + HCN_portion + NH3_portion + C2H6_portion + N2O_portion
        + CO_portion + Ar_portion;
    if (total <= 0) return earth_air;

    double sum = H2_portion*0.002016 + He_portion*0.004003 + N2_portion*0.028014
        + O2_portion*0.031998 + O3_portion*0.047997 + CO2_portion*0.044009
        + CH4_portion*0.016043 + SO2_portion*0.064064 + H2O_portion*0.018015
        + H2S_portion*0.034081 + HCN_portion*0.027025 + NH3_portion*0.017031
        + C2H6_portion*0.030069 + N2O_portion*0.044013 + CO_portion*0.028010
        + Ar_portion*0.039948;

    return sum / total;
}

void alienorum::AtmosphereComposition::generate_fictitious_gas_giant()
{
    double leftover = 1;
    He_portion = cel->cel_frand(0.01, 0.2);
    leftover -= He_portion;
    CH4_portion = cel->cel_frand(0.002, 0.005);
    leftover -= CH4_portion;
    NH3_portion = cel->cel_frand(0.0001, 0.0003);
    leftover -= NH3_portion;
    C2H6_portion = cel->cel_frand(0.000005, 0.000008);
    leftover -= C2H6_portion;
    H2O_portion = cel->cel_frand(0, 0.000005);
    leftover -= H2O_portion;
    H2_portion = leftover;

    enforce_integrity();
}

void alienorum::AtmosphereComposition::generate_fictitious_ice_giant()
{
    double leftover = 1;
    He_portion = cel->cel_frand(0.1, 0.3);
    leftover -= He_portion;
    CH4_portion = cel->cel_frand(0.001, 0.003);
    leftover -= CH4_portion;
    NH3_portion = cel->cel_frand(0.0001, 0.0003);
    leftover -= NH3_portion;
    C2H6_portion = cel->cel_frand(0.000005, 0.000008);
    leftover -= C2H6_portion;
    H2O_portion = cel->cel_frand(0, 0.000005);
    leftover -= H2O_portion;
    H2_portion = cel->cel_frand(0.7, 0.85);

    enforce_integrity();
}

void alienorum::AtmosphereComposition::generate_fictitious_venusian()       // also covers Mars-type atmospheres
{
    double leftover = 1;
    leftover -= (N2_portion = cel->cel_frand(0.01, 0.1));
    leftover -= (SO2_portion = cel->cel_frand(0.0001, 0.001));
    leftover -= (Ar_portion = cel->cel_frand(0.00001, 0.0001));
    leftover -= (H2O_portion = cel->cel_frand(0.00001, 0.0001));
    leftover -= (H2S_portion = cel->cel_frand(0.000001, 0.00001));
    leftover -= (CO_portion = cel->cel_frand(0.00001, 0.00003));
    leftover -= (He_portion = cel->cel_frand(0.00001, 0.00002));
    CO2_portion = leftover;

    enforce_integrity();
}

void alienorum::AtmosphereComposition::generate_fictitious_titanean()
{
    double leftover = 1;
    leftover -= (CH4_portion = cel->cel_frand(0.01, 0.1));
    leftover -= (H2_portion = cel->cel_frand(0.001, 0.005));
    leftover -= (C2H6_portion = cel->cel_frand(0.00001, 0.01));
    N2_portion = leftover;

    enforce_integrity();
}

void alienorum::AtmosphereComposition::generate_fictitious_habitable()
{
    if (cel->type == hycean)
    {
        generate_fictitious_gas_giant();
        return;
    }

    bool has_intense_volcanism = cel->cel_frand(0,1) < 0.4;
    bool has_free_oxygen = cel->cel_frand(0,1) < 0.03;           // yes I am an oxygen pessimist

    double leftover = 1;
    leftover -= (CH4_portion = cel->cel_frand(0, 0.0005));
    leftover -= (C2H6_portion = CH4_portion * cel->cel_frand(0.000001, 0.1));
    leftover -= (HCN_portion = cel->cel_frand(0, 0.001));
    leftover -= (NH3_portion = cel->cel_frand(0, 0.00001));
    leftover -= (Ar_portion = cel->cel_frand(0.00001, 0.005));
    leftover -= (CO2_portion = cel->cel_frand(0.00001, 0.01));
    leftover -= (CO_portion = CO2_portion * cel->cel_frand(0.00001, 0.01));
    leftover -= (H2O_portion = cel->cel_frand(0.001, 0.015));

    if (has_intense_volcanism)
    {
        leftover -= (SO2_portion = cel->cel_frand(0.0001, 0.001));
        leftover -= (H2S_portion = SO2_portion * cel->cel_frand(0.01, 0.5));
    }

    if (has_free_oxygen)
    {
        leftover -= (O2_portion = cel->cel_frand(0.0001, 0.7));
        leftover -= (O3_portion = O2_portion * cel->cel_frand(0.0001, 0.01));
        leftover -= (N2O_portion = O2_portion * cel->cel_frand(0.000001, 0.0001));
    }

    leftover -= (H2_portion = cel->cel_frand(0.001, 0.005));
    N2_portion = leftover;

    enforce_integrity();
}

void alienorum::AtmosphereComposition::generate_fictitious_for_planet(cel_obj_type t)       // does NOT cover habitable atmospheres - that's a separate call.
{
    if (t == gas_giant || t == hycean) generate_fictitious_gas_giant();
    else if (t == ice_giant) generate_fictitious_ice_giant();
    else if (t == rocky) generate_fictitious_venusian();
    else if (t == icy) generate_fictitious_titanean();
}
