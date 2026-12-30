#include "performance_options.h"

#include "housekeeping.h"
#include "inputs.h"
#include "dialogs.h"
#include "visuals.h"        // eclipse_obscuration(): an eclipse dims the daylight computed here
#include "classes/browncatalog.h"
#include "classes/tonight.h"
#include <cstdint>
#include <unordered_set>
#include <unordered_map>
#include <tuple>
#include <array>
#include <atomic>
#include <iterator>

#include "debris_disks.h"
using namespace alienorum;

void refresh_star_visibilities()
{
    int i;
    for (i=0; cels[i]; i++)
    {
        if (cels[i]->deleted) continue;
        if (cels[i]->typeclass() == class_star) ((Star*)cels[i])->is_really_truly_in_visible_box(here);
    }
}

Point viewer_displacement(const Point& motion, double elapsed_seconds)
{
    const double speed = motion.magnitude()*target_frame_rate;
    Point displacement = motion;
    if (speed < speed_of_light) displacement.scale(displacement.magnitude()/compute_time_dilation(speed));
    return displacement*(elapsed_seconds*target_frame_rate);
}

Point object_surface_axes(CelestialObject* body)
{
    if (body->typeclass() == class_moon)
    {
        const auto* moon = static_cast<const Moon*>(body);
        if (moon->width > zero_isnt_really_zero && moon->height > zero_isnt_really_zero
            && moon->depth > zero_isnt_really_zero)
            return Point(moon->width, moon->height, moon->depth) * .5;
    }
    const double equator = body->get_equatorial_radius();
    return Point(equator, equator * (1 - body->effective_oblateness()), equator);
}

void set_viewer_surface_location(bool also_set_plane)
{
    CelestialObject *cel = cels[whereami];
    if (cel->typeclass() == class_star)
    {
        view_mode = vm_spaceship;
        here = cels[whereami]->location;
        azimuth_correction = 0;
        npaz = 0;
        return;
    }
    here = cel->location;
    // A zero rotation period comes from catalog data, not from a mistake in this file, so it is
    // not something an assert can be responsible for: NDEBUG removes it and the division inside
    // timeofday() runs anyway. A body that does not rotate simply keeps longitude zero facing
    // where it started, which is the sensible reading of "no rotation" and what the rest of this
    // function then works from.
    if (!cel->sidereal_rotational_period)
    {
        if (!performance_enabled(78) || !cel->missing_rotation_reported)
        {
            std::cerr << "Warning: " << cel->name << " has no rotation period; treating it as fixed." << std::endl;
            if (performance_enabled(78)) cel->missing_rotation_reported = true;
        }
    }
    else if (performance_enabled(78) && cel->missing_rotation_reported)
    {
        cel->missing_rotation_reported = false;
    }

    const Point axes = object_surface_axes(cel);

    double observer_height = 0;
    if (view_mode == vm_horizon)
    {
        observer_height = fmax(0.01, viewer_eye_height);
        if (cel->surf_map && !uses_gaseous_map(cel->type))
        {
            observer_height += cel->typeclass() == class_planet || cel->typeclass() == class_moon
                ? static_cast<Planet*>(cel)->exposed_elevation(viewer_lat, viewer_lon)
                : cel->surf_map->elevation_at_bilinear(viewer_lat, viewer_lon);
        }
    }
    const double rotation_phase = cel->timeofday();
    struct SurfaceObserverContext
    {
        const CelestialObject* body = nullptr;
        std::array<double, 31> key = {};
        CelestialLocation observer, pole;
        double north = 0, correction = 0;
    };
    static SurfaceObserverContext context;
    std::array<double, 31> key = {};
    if (performance_enabled(12))
    {
        const auto& location = cel->location;
        size_t index = 0;
        for (const Point& point : {location.galactic_center, location.system_center, location.local_position,
            location.local_system_plane.v, location.orbital_plane.v, location.equatorial_plane.v})
        {
            key[index++] = point.x;
            key[index++] = point.y;
            key[index++] = point.z;
        }
        key[index++] = location.local_system_plane.a;
        key[index++] = location.orbital_plane.a;
        key[index++] = location.equatorial_plane.a;
        key[index++] = viewer_lat;
        key[index++] = viewer_lon;
        key[index++] = rotation_phase;
        key[index++] = axes.x;
        key[index++] = axes.y;
        key[index++] = axes.z;
        key[index++] = observer_height;
        key[index++] = also_set_plane;
        if (context.body == cel && context.key == key)
        {
            here = context.observer;
            if (also_set_plane)
            {
                npdummy.location = context.pole;
                npaz = context.north;
                azimuth_correction = context.correction;
            }
            viewchanged = true;
            return;
        }
    }

    Point cursor = Point::from_ra_dec(viewer_lon, viewer_lat, 1, 0);
    cursor.x *= axes.x;
    cursor.y *= axes.y;
    cursor.z *= axes.z;
    if (observer_height != 0)
    {
        cursor.scale(fmax(0.01, cursor.magnitude() + observer_height));
    }
    cursor = rotate3D(cursor, center, yaxis, -rotation_phase);
    cursor = rotate3D(cursor, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);

    here.local_position = cel->location.local_position + cursor;
    if (also_set_plane)
    {
        here.equatorial_plane = align_points_3d(cursor, yaxis, center);

        Point north_pole = rotate3D(yaxis, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);
        npdummy.location = cel->location;
        npdummy.location.local_position = north_pole;
        azimuth_correction = 0;
        npaz = fmod(npdummy.RA_as_radians(here, 0), _pi*2);
        azimuth_correction = -npaz;
    }

    if (performance_enabled(12))
    {
        context.body = cel;
        context.key = key;
        context.observer = here;
        if (also_set_plane)
        {
            context.pole = npdummy.location;
            context.north = npaz;
            context.correction = azimuth_correction;
        }
    }
    else context.body = nullptr;
    viewchanged = true;
}

namespace
{
    struct SurfaceDeparture
    {
        CelestialObject* body = nullptr;
        CelestialLocation origin;
        double time = 0;
        double light_time = 0;
        double radius_at_launch = 0, height_at_launch = 0;
        bool spaceship = false, follow_curvature = false;
    };

    SurfaceDeparture departure;

    double correct_light_time(const CelestialObject* body, double seconds)
    {
        return body == departure.body ? departure.light_time : seconds;
    }
}

namespace
{
    Point body_coordinates(Planet& body, Point offset)
    {
        const auto& plane = body.location.equatorial_plane;
        return rotate3D(rotate3D(offset, center, plane.v, plane.a), center, yaxis, body.timeofday());
    }

    Point normalized_axes(Point local, Point axes)
    {
        return Point(local.x / axes.x, local.y / axes.y, local.z / axes.z);
    }

    struct Contact
    {
        Planet* body = nullptr;
        double fraction = 1;
        double latitude = 0, longitude = 0;
    };

    void land(const Contact& hit)
    {
        departure = {};
        took_off_from = -1;
        tookoff_countdown = 0;
        whereami = hit.body->seqno;
        mycenobj = hit.body->cenobj;
        selected = trackidx = -1;
        velocity = center;
        spin = 0;
        viewer_lat = hit.latitude;
        viewer_lon = hit.longitude;
        viewer_locale.clear();
        viewer_tz = 0;
        save_viewer_latlon = false;
        view_mode = vm_horizon;
        vplane_mode = vplane_local;
        show_localsys = true;
        altitude = 0;
        set_viewer_surface_location(true);
        viewchanged = true;
    }

    // Transport the flight direction and camera together along a great circle.
    // Height is relative to the reference ellipsoid, so terrain can still be hit.
    struct SurfaceArc
    {
        Planet* body = nullptr;
        Point up, axis, axes;
        double height = 0, rise = 0, radius = 0;

        double sweep(double fraction) const
        {
            // Integrate horizontal speed divided by the changing flight radius.
            const double change = fraction * rise / radius;
            const double factor = change == 0 ? 1 : log1p(std::max(-.999999, change)) / change;
            return fraction * axis.magnitude() / radius * factor;
        }

        double datum(Point direction) const
        {
            return 1 / normalized_axes(body_coordinates(*body, direction), axes).magnitude();
        }

        Point offset(double fraction) const
        {
            const Point radial = rotate3D(up, center, axis, sweep(fraction));
            return radial * std::max(.001, datum(radial) + height + rise * fraction);
        }

        void turn() const
        {
            const Point forward = to_viewer_plane(Point(sin(azimuth_correction), 0, cos(azimuth_correction)), -1);
            const double angle = sweep(1);
            const Point radial = rotate3D(up, center, axis, angle);
            velocity = rotate3D(velocity, center, axis, angle);
            here.equatorial_plane = align_points_3d(radial, yaxis, center);
            const Point reference = to_viewer_plane(rotate3D(forward, center, axis, angle));
            azimuth_correction = atan2(reference.x, reference.z);
        }
    };

    SurfaceArc flight_arc(const Point& travel)
    {
        if (!departure.follow_curvature || vplane_mode != vplane_local || took_off_from < 0
            || took_off_from >= ncelobjs || cels[took_off_from] != departure.body
            || departure.body->deleted || velocity.magnitude() * target_frame_rate >= speed_of_light) return {};
        SurfaceArc arc;
        arc.body = static_cast<Planet*>(departure.body);
        arc.axes = object_surface_axes(arc.body);
        auto relative = here - arc.body->location;
        const Point start(relative);
        const double radius = start.magnitude();
        if (!(radius > 0 && std::min({arc.axes.x, arc.axes.y, arc.axes.z}) > 0)) return {};
        arc.up = start * (1 / radius);
        arc.height = radius - arc.datum(arc.up);
        arc.rise = travel.x * arc.up.x + travel.y * arc.up.y + travel.z * arc.up.z;
        arc.axis = compute_normal(center, arc.up, travel);
        arc.radius = radius;
        return arc;
    }

    void check_flight_path(Planet& world, const Point& start, const Point& travel, Contact& first, const SurfaceArc& arc)
    {
        const auto dot = [](Point a, Point b) { return a.x*b.x + a.y*b.y + a.z*b.z; };
        const Point axes = object_surface_axes(&world);
        const double radius = std::max({axes.x, axes.y, axes.z});
        if (!(std::min({axes.x, axes.y, axes.z}) > 0)) return;
        const bool mapped = world.surf_map && world.surf_map->has_bump_data() && !uses_gaseous_map(world.type);
        const double bound = mapped ? radius + std::max({radius, world.m_bump_scale, world.bump_height}) : radius;
        const double nearest = std::clamp(-dot(start, travel) / travel.squared_magnitude(), 0.0, first.fraction);
        if ((start + travel * nearest).squared_magnitude() > bound * bound) return;

        // In body coordinates the ellipsoid becomes a unit sphere. Include closest
        // approach even when both ends of the motion are above the surface.
        const Point origin = body_coordinates(world, start);
        const Point direction = body_coordinates(world, travel);
        const Point a = normalized_axes(origin, axes), b = normalized_axes(direction, axes);
        const double closest = std::clamp(-dot(a, b) / b.squared_magnitude(), 0.0, first.fraction);
        Contact hit{&world};
        const auto clearance = [&](double t)
        {
            const Point local = arc.body == &world
                ? body_coordinates(world, arc.offset(t)) : origin + direction * t;
            const Point unit = normalized_axes(local, axes);
            const double length = unit.magnitude();
            hit.latitude = atan2(unit.y, hypot(unit.x, unit.z));
            hit.longitude = atan2(-unit.x, unit.z);
            if (!(length > 0)) return -radius;
            const double terrain = mapped ? world.exposed_elevation(hit.latitude, hit.longitude) : 0;
            return local.magnitude() * (1 - 1 / length) - terrain;
        };
        double outside = 0;
        if (clearance(0) <= 0)
        {
            // A departure can start exactly on the boundary while travelling out.
            if (dot(a, b) >= 0) return;
            hit.fraction = 0;
            first = hit;
            return;
        }
        for (double end : {closest, first.fraction})
        {
            if (end <= outside) continue;
            const double begin = outside;
            const int steps = mapped ? 32 : 1;
            for (int i = 1; i <= steps; ++i)
            {
                double inside = begin + (end - begin) * i / steps;
                if (clearance(inside) > 0)
                {
                    outside = inside;
                    continue;
                }
                for (int iteration = 0; iteration < 52 && (inside - outside) * travel.magnitude() > .001; ++iteration)
                {
                    const double middle = (outside + inside) * .5;
                    if (clearance(middle) > 0) outside = middle;
                    else inside = middle;
                }
                clearance(inside);
                hit.fraction = inside;
                first = hit;
                return;
            }
        }
    }
}

void advance_viewer(double elapsed_seconds)
{
    const Point travel = viewer_displacement(velocity, elapsed_seconds);
    if (whereami < 0 && view_mode == vm_spaceship && travel.squared_magnitude() > 0)
    {
        const auto arc = flight_arc(travel);
        const Point displacement = arc.body ? arc.offset(1) - arc.offset(0) : travel;
        Contact first;
        for (int index : frame_active_world_candidates())
        {
            auto* world = static_cast<Planet*>(cels[index]);
            if (world->deleted || spaceship_launch_protected(world)) continue;
            auto offset = here - world->location;
            check_flight_path(*world, Point(offset), displacement, first, arc);
        }
        if (first.body)
        {
            land(first);
            return;
        }
        if (arc.body)
        {
            here.local_position += displacement;
            arc.turn();
            return;
        }
    }
    here.local_position += travel;
}

void land_inside_world(Planet& world)
{
    const Point axes = object_surface_axes(&world);
    if (!(std::min({axes.x, axes.y, axes.z}) > 0)) return;
    const auto unit = normalized_axes(body_coordinates(world, center - world.tmprel), axes);
    land({&world, 0, atan2(unit.y, hypot(unit.x, unit.z)), atan2(-unit.x, unit.z)});
}

void begin_spaceship_departure()
{
    auto* body = cels[whereami];
    if (body->typeclass() != class_planet && body->typeclass() != class_moon) return;
    const double radius = here.distance_to(body->location);
    departure = {body, body->location, simnow, radius / speed_of_light, radius,
        radius - body->get_equatorial_radius(), true};
}

bool spaceship_launch_protected(const CelestialObject* body)
{
    if (view_mode != vm_spaceship || whereami >= 0 || tookoff_countdown <= 0
        || took_off_from != body->seqno) return false;
    return (departure.spaceship && departure.body == body)
        || velocity.magnitude() * target_frame_rate >= speed_of_light;
}

void begin_surface_departure()
{
    set_viewer_surface_location(true);
    auto* body = cels[whereami];
    const double radius = here.distance_to(body->location);
    departure = {body, body->location, simnow, radius / speed_of_light, radius};
    if (body->typeclass() != class_planet && body->typeclass() != class_moon) return;
    departure.height_at_launch = static_cast<Planet*>(body)->exposed_elevation(viewer_lat, viewer_lon)
        + std::max(.01, viewer_eye_height);
    departure.follow_curvature = altitude <= 15 * fiftyseventh;
    if (departure.follow_curvature) vplane_mode = vplane_local;
}

std::optional<AtmosphericSample> departing_atmosphere()
{
    if (!departure.body || view_mode != vm_spaceship || whereami >= 0 || took_off_from < 0
        || took_off_from >= ncelobjs || cels[took_off_from] != departure.body) return std::nullopt;
    auto* body = departure.body;
    if ((body->typeclass() != class_planet && body->typeclass() != class_moon)
        || uses_gaseous_map(body->type)) return std::nullopt;
    const double rise = here.distance_to(body->location) - departure.radius_at_launch;
    const auto air = static_cast<Planet*>(body)->atmosphere_at_height(departure.height_at_launch + rise);
    if (!(air.pressure_pa > 0)) return std::nullopt;
    return air;
}

bool go_to_celestial_object(int index)
{
    if (!cels || index < 0 || index >= ncelobjs || !cels[index] || cels[index]->deleted) return false;
    whereami = index;
    reset_closed_object_editor();
    return true;
}

void go_to_tonight()
{
    int earth = 0;
    while (earth < ncelobjs && (!cels[earth] || cels[earth]->deleted || cels[earth]->typeclass() != class_planet
        || (strcmp(cels[earth]->name, "Earth") && cels[earth]->origname != "Earth")))
    {
        ++earth;
    }
    if (!go_to_celestial_object(earth)) return;

    auto* body = static_cast<Planet*>(cels[earth]);
    const auto* light = body->get_light_center();
    const double initial = JDnow;
    const double initial_seconds = simnow;
    double target = initial;
    if (light && light != body)
    {
        target = tonight_jd(initial, [&](double jd)
        {
            simnow = initial_seconds + (jd - initial) * oneday;
            body->update_location(simnow);
            CelestialLocation relative = CelestialLocation(light->location) - body->location;
            const Point sun(relative);
            const auto& plane = body->location.equatorial_plane;
            const Point equatorial = rotate3D(sun, center, plane.v, plane.a);
            const double declination = std::atan2(equatorial.y, std::hypot(equatorial.x, equatorial.z));
            const double phase = body->local_solar_time(viewer_home_lon);
            const double sine = sin(viewer_home_lat) * sin(declination)
                - cos(viewer_home_lat) * cos(declination) * cos(phase);
            return SolarSample{asin(std::clamp(sine, -1.0, 1.0)) * fiftyseven, phase * 12 / _pi};
        });
        simnow = initial_seconds;
        body->update_location(simnow);
    }

    velocity = center;
    spin = 0;
    selected = trackidx = -1;
    viewer_lat = viewer_home_lat;
    viewer_lon = viewer_home_lon;
    viewer_tz = viewer_home_tz;
    viewer_dst = viewer_home_dst;
    viewer_locale.clear();
    save_viewer_latlon = false;
    view_mode = vm_horizon;
    vplane_mode = vplane_local;
    show_localsys = true;
    set_viewer_location_and_plane();
    if (target > initial) step_simulation_time(target - initial, false);
    else compute_object_draw_coordinates();
}

void set_viewer_location_and_plane()
{
    if (whereami < 0)
    {
        view_mode = vm_spaceship;
        save_viewer_latlon = true;
        if (vplane_mode == vplane_ICRF)
        {
            here.equatorial_plane = {};
        }
        else if (vplane_mode == vplane_galactic)
        {
            here.equatorial_plane = cels && inside_galaxy_idx >= 0 && inside_galaxy_idx < ncelobjs
                && cels[inside_galaxy_idx] && !cels[inside_galaxy_idx]->deleted
                ? cels[inside_galaxy_idx]->location.equatorial_plane
                : align_points_3d(galactic_north, yaxis, center);
        }
        return;
    }

    if (view_mode != vm_model && view_mode != vm_system && cels[whereami]->typeclass() == class_satellite)
    {
        view_mode = vm_spaceship;

        const auto* orbit = cels[whereami]->orbit;
        if (vplane_mode == vplane_local && orbit && orbit->center)
        {
            here = cels[whereami]->location;
            // Cancel shared coordinate origins before converting to meters.
            // Absolute galactic positions lose the precision of a satellite orbit.
            CelestialLocation relative = cels[whereami]->location - orbit->center->location;
            const Point outward(relative);
            Point zenith = outward;
            if (satview_upsidedown) zenith *= -1;
            here.equatorial_plane = align_points_3d(zenith, yaxis, center);
            const auto& orbital_plane = cels[whereami]->location.orbital_plane;
            const Point pole = rotate3D(Point(0, 1, 0), center, orbital_plane.v, -orbital_plane.a);
            const Point forward(outward.y * pole.z - outward.z * pole.y,
                outward.z * pole.x - outward.x * pole.z, outward.x * pole.y - outward.y * pole.x);
            const Point local_forward = to_viewer_plane(forward);
            azimuth_correction = std::atan2(local_forward.x, local_forward.z);
            viewchanged = true;
            return;
        }
    }

    if (view_mode == vm_model) here = cels[whereami]->location;

    if (view_mode == vm_system)
    {
        if (mycenobj) here = mycenobj->location;
    }
    else if (vplane_mode == vplane_local && (view_mode == vm_spaceship || view_mode == vm_skymap || view_mode == vm_model))
    {
        // Issue #98 debug code - preserve and come back to it when more time and less sleep debt:
        // if (cels[whereami]->orbit) std::cout << cels[whereami]->orbit->center << "%" << cels[whereami]->orbit->period << std::endl;

        // Issue #98 quick fix
        if (!cels[whereami]->location.orbital_plane.a && !cels[whereami]->location.orbital_plane.v.magnitude()
            && cels[whereami]->orbit && cels[whereami]->orbit->center && !cels[whereami]->orbit->period)
        {
            cels[whereami]->location.equatorial_plane = cels[whereami]->location.orbital_plane = cels[whereami]->location.local_system_plane
                = cels[whereami]->orbit->center->location.local_system_plane;
            cels[whereami]->location.local_position = (Point)cels[whereami]->location - (Point)cels[whereami]->orbit->center->location;
            cels[whereami]->location.system_center = cels[whereami]->orbit->center->location.system_center;
            cels[whereami]->location.galactic_center = cels[whereami]->orbit->center->location.galactic_center;
        }

        here = cels[whereami]->location;

        // Issue #98 debug code - preserve and come back to it when more time and less sleep debt:
        #if 0
        std::cout << "Viewer location: " << here.system_center << ":" << here.local_position
            << "\n\tsystem plane=" << here.local_system_plane
            << "\n\torbital plane=" << here.orbital_plane
            << "\n\tequatorial plane=" << here.equatorial_plane
            << std::endl << std::endl;
        #endif

        azimuth_correction = 0;
        npaz = 0;
    }
    else if (view_mode == vm_horizon)
    {
        set_viewer_surface_location(true);
    }
    else if (is_surface_map_view(view_mode))
    {
        here = cels[whereami]->location;
        azimuth_correction = 0;
        npaz = 0;
    }
    else if (vplane_mode == vplane_ICRF)
    {
        here = cels[whereami]->location;
        here.equatorial_plane.a = 0;
    }
    else if (vplane_mode == vplane_ecliptic)
    {
        here = cels[whereami]->location;
        here.equatorial_plane = here.orbital_plane;
    }
    else if (vplane_mode == vplane_galactic && inside_galaxy_idx >= 0)
    {
        here = cels[whereami]->location;
        here.equatorial_plane = cels[inside_galaxy_idx]->location.equatorial_plane;
    }

    if (view_mode == vm_model)
    {
        azimuth_correction = npaz = 0;
        // Move back along the view axis so changing either angle orbits the focus.
        const Point offset(Cartesian2D(0, 0), 2.25 * stellar_neighborhood_scale(), azimuth, altitude, 1.0);
        here.local_position -= to_viewer_plane(offset, -1);
    }
}

double dispw, disph, celmasslim;
namespace
{
    struct StellarUpdateStamp
    {
        Star* star = nullptr;
        CelestialObject* center = nullptr;
        double epoch = 0;
        uint64_t generation = 0;
    };
    struct StellarUpdateFrame;
    thread_local std::vector<StellarUpdateStamp> stellar_update_stamps;
    thread_local uint64_t stellar_update_generation = 0;
    thread_local StellarUpdateFrame* stellar_update_frame = nullptr;

    struct StellarUpdateFrame
    {
        uint64_t generation;
        StellarUpdateFrame* previous;

        StellarUpdateFrame() : generation(++stellar_update_generation), previous(stellar_update_frame)
        {
            if (!generation)
            {
                for (auto& stamp : stellar_update_stamps) stamp.generation = 0;
                generation = ++stellar_update_generation;
            }
            stellar_update_stamps.resize(ncelobjs);
            stellar_update_frame = this;
        }

        ~StellarUpdateFrame()
        {
            stellar_update_frame = previous;
        }
    };
}

static bool update_stellar_lineage(Star *member, double epoch, double orbital_epoch)
{
    Star *lineage[26];
    int count = 0;
    while (member)
    {
        if (count == 26) return false;
        for (int ancestor = 0; ancestor < count; ++ancestor)
        {
            if (lineage[ancestor] == member) return false;
        }
        lineage[count++] = member;
        if (!member->orbit || !member->orbit->center || member->orbit->center->typeclass() != class_star) break;
        member = static_cast<Star*>(member->orbit->center);
    }
    while (count)
    {
        Star *ancestor = lineage[--count];
        // Catalog astrometry already represents received light at its reference epoch.
        const double update_epoch = ancestor->orbit ? orbital_epoch : epoch;
        StellarUpdateStamp* stamp = nullptr;
        // Independent astrometry is reusable; orbital members retain parent-state updates.
        // Variable brightness also depends on viewer-relative state, so always update it.
        if (stellar_update_frame && !ancestor->orbit && !ancestor->variability_period && !ancestor->deleted
            && ancestor->volumetric_mean_radius > 0 && std::isfinite(ancestor->volumetric_mean_radius)
            && ancestor->seqno >= 0 && ancestor->seqno < static_cast<int>(stellar_update_stamps.size())
            && cels[ancestor->seqno] == ancestor)
            stamp = &stellar_update_stamps[ancestor->seqno];
        const bool reused = stamp && stamp->generation == stellar_update_frame->generation
            && stamp->star == ancestor && stamp->epoch == update_epoch && stamp->center == mycenobj;
        if (!reused)
        {
            ancestor->update_location(update_epoch);
            if (stamp)
            {
                stamp->star = ancestor;
                stamp->center = mycenobj;
                stamp->epoch = update_epoch;
                stamp->generation = stellar_update_frame->generation;
            }
        }
        CelestialLocation relative = ancestor->location - here;
        ancestor->tmprel = Point(relative);
    }
    return true;
}

namespace
{
    using FrameContext = std::tuple<CelestialObject*, int, int, int, int, double, double, ViewMode,
        std::array<double, 9>>;
    struct FrameObjects
    {
        std::atomic<bool> dirty{true};
        bool prepared = false, published = false, initialize_projection = true, orbits_ready = false;
        CelestialObject** array = nullptr;
        int count = -1;
        FrameContext context;
        std::vector<std::pair<int, const DebrisBelt*>> belts;
        std::vector<int> other, all, worlds, candidates, projected, bright, orbits;
        std::vector<const CelestialObject*> hosts;
        std::vector<cel_obj_class> classes;
        std::unordered_map<const CelestialObject*, std::vector<int>> systems;
        std::unordered_set<int> active;
        std::vector<std::pair<int, CelestialObject*>> previous;
    };
    FrameObjects& frame_objects()
    {
        // The registry also serves catalog teardown during process shutdown.
        static FrameObjects* state = new FrameObjects;
        return *state;
    }
    bool frame_location_pass = false;
    FrameContext frame_context()
    {
        return {mycenobj, whereami, selected, trackidx, editidx, zoom, dispcx, view_mode,
            {here.galactic_center.x, here.galactic_center.y, here.galactic_center.z,
                here.system_center.x, here.system_center.y, here.system_center.z,
                here.local_position.x, here.local_position.y, here.local_position.z}};
    }
    bool frame_matches()
    {
        const auto& state = frame_objects();
        return state.prepared && !state.dirty && state.array == cels && state.count == ncelobjs
            && state.context == frame_context();
    }
    void prepare_frame_objects()
    {
        auto& state = frame_objects();
        if (state.dirty || state.array != cels || state.count != ncelobjs)
        {
            state.other.clear();
            state.belts.clear();
            state.all.clear();
            state.systems.clear();
            state.hosts.assign(ncelobjs, nullptr);
            if (performance_enabled(8)) state.classes.assign(ncelobjs, class_unknown);
            else state.classes.clear();
            for (int index = 0; index < ncelobjs; ++index)
            {
                auto* object = cels[index];
                if (!object) continue;
                state.all.push_back(index);
                state.hosts[index] = object->cenobj;
                const auto cls = object->typeclass();
                if (cls == class_star)
                {
                    if (auto* belt = debris_belt(*static_cast<Star*>(object))) state.belts.emplace_back(index, belt);
                }
                if (performance_enabled(8)) state.classes[index] = cls;
                if (cls == class_planet || cls == class_moon) state.systems[object->cenobj].push_back(index);
                else state.other.push_back(index);
            }
            state.array = cels;
            state.count = ncelobjs;
            state.dirty = false;
            state.initialize_projection = true;
        }
        state.active.clear();
        const auto include_system = [&](const CelestialObject* root)
        {
            const auto found = state.systems.find(root);
            if (found != state.systems.end())
                for (int index : found->second) if (!cels[index]->deleted) state.active.insert(index);
        };
        include_system(mycenobj);
        if (view_mode == vm_model)
        {
            for (const auto& system : state.systems) include_system(system.first);
        }
        else for (int index : {whereami, selected, trackidx, editidx})
        {
            if (index < 0 || index >= ncelobjs || !cels[index] || cels[index]->deleted) continue;
            const auto* target = cels[index];
            const auto cls = target->typeclass();
            if (cls == class_planet || cls == class_moon) state.active.insert(index);
            const auto* root = target->cenobj ? target->cenobj : target;
            if (cls == class_planet || cls == class_moon) include_system(root);
            else if (cls == class_star && zoom > 1)
            {
                const auto found = state.systems.find(root);
                if (found == state.systems.end()) continue;
                const double distance = CelestialLocation(root->location).distance_to(here);
                for (int child : found->second)
                {
                    if (cels[child]->deleted || !cels[child]->cenobj || state.active.count(child)) continue;
                    double extent = 0;
                    const CelestialObject* cursor = cels[child];
                    for (int depth = 0; cursor && cursor->orbit && depth < 32; ++depth)
                    {
                        extent += cursor->orbit->semimajor_axis * (1 + cursor->orbit->eccentricity);
                        cursor = cursor->orbit->center;
                        if (cursor && cursor->typeclass() == class_star) break;
                    }
                    if (extent * zoom * dispcx >= std::max(1.0, distance)) state.active.insert(child);
                }
            }
        }
        auto& worlds = state.worlds;
        worlds.assign(state.active.begin(), state.active.end());
        std::sort(worlds.begin(), worlds.end());
        state.candidates.clear();
        state.candidates.reserve(state.other.size() + worlds.size());
        std::merge(state.other.begin(), state.other.end(), worlds.begin(), worlds.end(),
            std::back_inserter(state.candidates));
        if (!performance_enabled(2)) state.candidates = state.all;
        state.context = frame_context();
        state.prepared = true;
        state.published = false;
    }
    void reset_projection(int index, CelestialObject* object)
    {
        if (vmag_cache) vmag_cache[index] = 999;
        object->drawnx = object->drawnxmin = object->drawnxmax
            = object->drawny = object->drawnymin = object->drawnymax = -1e9;
        object->onscreen = object->label_shown = false;
    }
}

void invalidate_frame_objects()
{
    auto& objects = frame_objects();
    if (!objects.dirty) invalidate_eclipse_casters();
    objects.dirty = true;
}

const std::vector<int>& frame_object_candidates()
{
    if (!frame_matches()) prepare_frame_objects();
    return frame_objects().candidates;
}

const std::vector<std::pair<int, const DebrisBelt*>>& frame_debris_disks()
{
    if (!frame_matches()) prepare_frame_objects();
    return frame_objects().belts;
}

const std::vector<int>& frame_active_world_candidates()
{
    if (!frame_matches()) prepare_frame_objects();
    return frame_objects().worlds;
}

const std::vector<int>& frame_draw_candidates()
{
    const auto& fallback = frame_object_candidates();
    return (performance_enabled(5) || view_mode == vm_model) && frame_objects().published
        ? frame_objects().projected : fallback;
}

const std::vector<int>& frame_orbit_candidates()
{
    const auto& fallback = frame_object_candidates();
    const auto& state = frame_objects();
    return performance_enabled(68) && state.published && state.orbits_ready ? state.orbits : fallback;
}

const std::vector<int>& frame_bright_candidates()
{
    const auto& fallback = frame_object_candidates();
    return performance_enabled(5) && frame_objects().published ? frame_objects().bright : fallback;
}

bool picking_cpu_reference = false;

const std::vector<int>& frame_pick_candidates()
{
    const auto& candidates = performance_enabled(73) && !picking_cpu_reference
        ? frame_draw_candidates() : frame_object_candidates();
    return view_mode == vm_system || is_surface_map_view(view_mode) ? frame_objects().all : candidates;
}

bool object_passes_exoplanet_filter(const CelestialObject* object)
{
    if (show_tentative_exoplanets) return true;
    for (auto current = object; current;)
    {
        const auto cls = current->typeclass();
        if (cls == class_planet && static_cast<const Planet*>(current)->catalog_candidate) return false;
        if (cls == class_star || !current->orbit) break;
        const auto* parent = current->orbit->center;
        if (parent == current || parent == object) break;
        current = parent;
    }
    return true;
}

bool planetary_system_is_active(const CelestialObject* cel)
{
    if (view_mode == vm_model) return true;
    const cel_obj_class cls = cel->typeclass();
    if (cls != class_planet && cls != class_moon) return true;
    if (performance_enabled(1) && frame_matches() && cel->seqno >= 0 && cel->seqno < ncelobjs
        && cels[cel->seqno] == cel
        && frame_objects().hosts[cel->seqno] == cel->cenobj)
        return frame_objects().active.count(cel->seqno) != 0;
    if (cel->cenobj == mycenobj) return true;
    for (int index : {whereami, selected, trackidx, editidx})
    {
        if (index < 0 || index >= ncelobjs || !cels[index] || cels[index]->deleted) continue;
        const CelestialObject* target = cels[index];
        if (target == cel) return true;
        const CelestialObject* target_system = target->cenobj ? target->cenobj : target;
        if (!cel->cenobj || target_system != cel->cenobj) continue;
        if (target->typeclass() == class_planet || target->typeclass() == class_moon) return true;
        if (target->typeclass() != class_star || !(zoom > 1)) continue;
        // A selected/ tracked stellar system becomes relevant when its orbits resolve on screen.
        double extent = 0;
        const CelestialObject* cursor = cel;
        for (int depth = 0; cursor && cursor->orbit && depth < 32; ++depth)
        {
            extent += cursor->orbit->semimajor_axis*(1+cursor->orbit->eccentricity);
            cursor = cursor->orbit->center;
            if (cursor && cursor->typeclass() == class_star) break;
        }
        const double distance = cel->cenobj->location.distance_to(here);
        if (extent*zoom*dispcx >= std::max(1.0, distance)) return true;
    }
    return false;
}

bool compute_object_location(CelestialObject* cel, bool* relative_valid)
{
    const auto mark_relative = [&](bool valid)
    {
        if (performance_enabled(13) && relative_valid) *relative_valid = valid;
    };
    mark_relative(false);
    if (!frame_location_pass && cel->typeclass() == class_planet)
        static_cast<Planet*>(cel)->refresh_host_statistics_if_changed();
    if (!planetary_system_is_active(cel))
    {
        cel->drawnx = cel->drawny = -1e9;
        return false;
    }
    bool star_in_box;
    int i = cel->seqno;
    const bool system_object = view_mode == vm_system && mycenobj &&
        (cel == mycenobj || cel->cenobj == mycenobj);

    CelestialLocation tmp = cel->location - here;
    cel->tmprel = Point(tmp);
    mark_relative(true);
    double viewer_distance = cel->tmprel.magnitude();
    double light_travel_time = system_object || view_mode == vm_model ? 0
        : correct_light_time(cel, viewer_distance / speed_of_light);
    double AU_zoomed_squared = AU*AU*zoom*zoom;

    // Nothing about this depends on cel, but the dialogs call this function on a single object
    // outside any frame loop and would notice it going missing -- so memoize rather than hoist it
    // into the caller. A pow() and a log() apiece, over every object in the catalog, every frame.
    {
        static double mla_zoom = -1e300, mla_limit = -1e300, mla_value = 0;
        if (zoom != mla_zoom || normal_best_mag_limit != mla_limit)
        {
            mla_value = log(pow(magnbase, normal_best_mag_limit)*zoom) * invlogmagnbase;
            mla_zoom = zoom;
            mla_limit = normal_best_mag_limit;
        }
        mag_limit_adjusted = mla_value;
    }
    switch (cel->typeclass())
    {
        case class_star:
        // ((Star*)cel), not ((Star*)cels[i]): the two are the same object -- i is cel->seqno --
        // but only the first is guaranteed a Star by the case label we are standing in, and the
        // second form is what made the identical test in draw_objects() a genuine bad cast.
        if (view_mode == vm_model) star_in_box = true;
        else if ((star_in_box = (i
            ? ((cel->cenobj == mycenobj && mycenobj)
                || ((Star*)cel)->is_in_visible_box(Point(here))
                || ((Star*)cel)->is_faved
                || (cbolbls_selected_idx == lbltype_planets && (((Star*)cel)->get_planet_count() >= planets_lblcut) )
                || (cbolbls_selected_idx == lbltype_planethz && (((Star*)cel)->get_hz_planet_count()) )
                )
            : true))) num_stars_in_box++;              // ANC
        if (i > 0)
        {
            ((Star*)cel)->tmp_vis_flag = star_in_box;
            if (!system_object && i!=selected && i!=trackidx && i!=editidx && i!=whereami && cel->cenobj!=mycenobj && !((Star*)cel)->is_faved)
            {
                if (view_mode != vm_model && !star_in_box && !((Star*)cel)->is_universally_visible()
                    && (cbolbls_selected_idx != lbltype_planets  || (((Star*)cel)->get_planet_count() < planets_lblcut) )
                    && (cbolbls_selected_idx != lbltype_planethz || !(((Star*)cel)->get_hz_planet_count()) )
                    )
                {
                    cel->drawnx = cel->drawny = -1e9;
                    return false;
                }
                if (!redo_proper_motions && !cel->orbit && !((Star*)cel)->variability_period) return false;
            }
        }

        mark_relative(false);
        if (!update_stellar_lineage(static_cast<Star*>(cel), simnow, simnow - light_travel_time)) return false;
        tmp = cel->location - here;
        cel->tmprel = Point(tmp);
        mark_relative(true);
        if (!system_object && view_mode != vm_model && i > 0 && whereami >= 0 && cel->tmprel.magnitude() < cels[whereami]->volumetric_mean_radius)
        {
            cel->drawnx = cel->drawny = -1e9;
            return false;
        }
        break;

        case class_planet:
        if (i > 0 && view_mode != vm_model)
        {
            if (!system_object && i!=selected && i!=trackidx && i!=editidx && i!=whereami)
            {
                if (cel->cenobj == mycenobj && cel->orbit &&
                    (
                        ((cel->mass < celmasslim)
                        && (cel->tmprel.squared_magnitude() > AU_zoomed_squared)
                    ))
                    // Second argument is a phase angle in radians, so zero is opposition, the
                    // body at its very brightest -- which is the right question to ask here,
                    // where all we want to know is whether it could ever be worth drawing. The
                    // old 1 was a radian, 57 degrees of gibbous, and phase_brightness() puts a
                    // world there at 0.23 of full where the old linear ramp claimed 0.68: left
                    // alone it would have quietly culled bodies that used to make the cut.
                    && (((Planet*)cel)->viewer_reflectance_magnitude(here, 0, mycenobj->absolute_magnitude, cel->orbit->semimajor_axis) > mag_limit_adjusted))
                {
                    cel->drawnx = cel->drawny = -1e9;
                    return false;
                }
            }
        }
        mark_relative(false);
        cel->set_texture_light_time(light_travel_time);
        ((Planet*)cel)->update_location(simnow - light_travel_time);
        break;

        case class_moon:
        if (i > 0 && view_mode != vm_model)
        {
            if (!system_object && i!=selected && i!=trackidx && i!=editidx && i!=whereami)
            {
                if (cel->cenobj == mycenobj && cel->orbit &&
                    (
                            ((cel->mass >= celmasslim)
                        && (cel->tmprel.squared_magnitude() > AU_zoomed_squared)
                    ))
                    // Zero phase angle, i.e. the moon at opposition and fully lit -- see the
                    // matching test in the class_planet case above.
                    && (((Planet*)cel)->viewer_reflectance_magnitude(here, 0, mycenobj->absolute_magnitude, cel->orbit->semimajor_axis) > mag_limit_adjusted))
                {
                    cel->drawnx = cel->drawny = -1e9;
                    return false;
                }
            }
        }
        mark_relative(false);
        ((Moon*)cel)->update_location(simnow - light_travel_time);
        break;

        case class_comet:
        mark_relative(false);
        ((Comet*)cel)->update_location(simnow - light_travel_time);
        break;

        case class_satellite:
        mark_relative(false);
        ((Satellite*)cel)->update_location(simnow - light_travel_time);

        default:
        ;
    }

    return true;
}

static CelestialObject* follow_departing_surface()
{
    if (!departure.body) return nullptr;
    if (whereami >= 0 || view_mode != vm_spaceship || took_off_from < 0 || took_off_from >= ncelobjs
        || cels[took_off_from] != departure.body || departure.body->deleted || !velocity.magnitude()
        || velocity.magnitude() * target_frame_rate >= speed_of_light)
    {
        departure = {};
        return nullptr;
    }

    auto* body = departure.body;
    std::vector<CelestialObject*> lineage{body};
    while (lineage.back()->orbit && lineage.back()->orbit->center && lineage.size() < 32)
    {
        lineage.push_back(lineage.back()->orbit->center);
    }
    for (auto i = lineage.rbegin(); i != lineage.rend(); ++i)
    {
        compute_object_location(*i);
    }

    // Carry the exact change in the apparent center during local ascent. The orbit
    // advances between frames even when the camera has just left the surface.
    auto center_change = body->location - departure.origin;
    const Point drift(center_change);
    here.local_position += drift;
    const double elapsed = simnow - departure.time;
    const double clearance = here.distance_to(body->location) - departure.radius_at_launch;
    if (elapsed > 0 && clearance >= std::max(1000.0, .01 * departure.radius_at_launch))
    {
        velocity += drift * (1 / (elapsed * target_frame_rate));
        departure = {};
    }
    else
    {
        departure.origin = body->location;
        departure.time = simnow;
    }
    return body;
}

void compute_object_draw_coordinates()
{
    num_stars_in_box = 0;
    if (!ncelobjs) return;
    StellarUpdateFrame update_frame;
    struct LocationPass
    {
        bool saved = frame_location_pass;
        LocationPass() { frame_location_pass = true; }
        ~LocationPass() { frame_location_pass = saved; }
    } location_pass;
    Planet::reconcile_host_statistics();
    if (!performance_enabled(4))
    {
        for (int index = 0; index < ncelobjs; ++index)
        {
            if (cels[index] && !cels[index]->deleted && cels[index]->typeclass() == class_planet)
                static_cast<Planet*>(cels[index])->refresh_host_statistics_if_changed();
        }
    }
    auto& objects = frame_objects();
    objects.prepared = objects.published = false;

    if (redo_proper_motions)
    {
        // A time jump must move stars before old visibility boxes can reject them.
        for (int index = 0; index < ncelobjs; ++index)
        {
            if (!cels[index] || cels[index]->deleted || cels[index]->typeclass() != class_star) continue;
            Star *star = static_cast<Star*>(cels[index]);
            update_stellar_lineage(star, simnow, simnow);
        }
    }

    int i, j, n;
    dispw = dispcx*2;
    disph = dispcy*2;
    celmasslim = lbllsys_mass_lim * 1000;

    eclipsed_light = nullptr;
    eclipsed_fraction = 0;
    if (whereami >= 0) mycenobj = cels[whereami]->cenobj;
    double mycenobj_distsq = mycenobj ? mycenobj->location.squared_distance_to(here) : 0;
    // The bounding-cube pre-filter in the loop below compares against a length, not a squared
    // one, so take the root once here rather than per object.
    double mycenobj_dist = sqrt(mycenobj_distsq);
    if (whereami >= 0)
    {
        std::vector<CelestialObject*> have_to_know;
        CelestialObject *cursor = cels[whereami];
        have_to_know.push_back(cursor);
        while (cursor->orbit && cursor->orbit->center)
        {
            cursor = cursor->orbit->center;
            have_to_know.insert(have_to_know.begin(), cursor);
        }

        n = have_to_know.size();
        for (i=0; i<2; i++)
        {
            for (j=0; j<n; j++)
                compute_object_location(have_to_know[j]);

            set_viewer_location_and_plane();
        }
    }

    const auto* departure_body = follow_departing_surface();
    // Orbital tracking can outlast the short spaceship launch grace period.
    if (tookoff_countdown > 0 && (!departure_body || departure.spaceship)) --tookoff_countdown;
    if (!departure_body && !tookoff_countdown) took_off_from = -1;

    if (redo_proper_motions) refresh_star_visibilities();

    prepare_frame_objects();
    if (objects.initialize_projection)
    {
        for (int index : objects.all) reset_projection(index, cels[index]);
        objects.initialize_projection = false;
    }
    CelestialObject* initial_center = mycenobj;
    for (int index : objects.candidates)
    {
        i = index;
        if (cels[i]->deleted) continue;
        bool relative_valid = false;
        const bool updated = cels[i] == departure_body
            || compute_object_location(cels[i], performance_enabled(13) ? &relative_valid : nullptr);
        const bool cached_visible_star = (performance_enabled(8) ? objects.classes[i] : cels[i]->typeclass()) == class_star &&
            static_cast<Star*>(cels[i])->tmp_vis_flag;
        if (!updated && !cached_visible_star) continue;

        if (!relative_valid)
        {
            CelestialLocation tmp = cels[i]->location - here;
            cels[i]->tmprel = Point(tmp);
        }

        // If entering a new star system, change allegiance to new center object.
        if (whereami < 0 && cels[i]->type == star
            && fabs(cels[i]->tmprel.x) < mycenobj_dist
            && fabs(cels[i]->tmprel.y) < mycenobj_dist
            && fabs(cels[i]->tmprel.z) < mycenobj_dist
            && cels[i]->tmprel.squared_magnitude() < mycenobj_distsq)
        {
            mycenobj = cels[i]->cenobj;
            mycenobj_distsq = cels[i]->tmprel.squared_magnitude();
            mycenobj_dist = sqrt(mycenobj_distsq);
            here.rebase_system(mycenobj->location);
        }
    }

    if (initial_center != mycenobj)
    {
        prepare_frame_objects();
        for (int index : objects.candidates)
        {
            const auto cls = (performance_enabled(8) ? objects.classes[index] : cels[index]->typeclass());
            if (!cels[index]->deleted && cels[index] != departure_body && (cls == class_planet || cls == class_moon))
                compute_object_location(cels[index]);
        }
    }
    Planet::reconcile_host_statistics();
    if (mycenobj)
    {
        if (whereami < 0) here.rebase_system(mycenobj->location);
        else
        {
            here.system_center = mycenobj->location.system_center;
            here.galactic_center = mycenobj->location.galactic_center;
        }

        static CelestialObject *llmycen = nullptr;
        if (llmycen != mycenobj)
        {
            lsyscache.clear();
            llmycen = mycenobj;
        }
        if ((explorer || view_mode == vm_system) && !lsyscache.size())
        {
            for (i=0; cels[i]; i++)
            {
                if (cels[i]->deleted || cels[i]->cenobj != mycenobj) continue;
                lsyscache.push_back(cels[i]);
            }

            std::sort(lsyscache.begin(), lsyscache.end(), [](const CelestialObject* a, const CelestialObject* b)
            {
                if (!a) return b != nullptr; 
                if (!b) return false;
                
                return *a < *b;
            });
        }
    }

    if (!frame_matches()) prepare_frame_objects();
    refresh_eclipse_casters();
    std::unordered_set<int> model_stars;
    if (view_mode == vm_model)
    {
        const auto& stars = stellar_neighborhood_stars();
        model_stars.insert(stars.begin(), stars.end());
        num_stars_in_box = static_cast<int>(stars.size());
    }
    set_viewer_location_and_plane();
    myeq = whereami >= 0 ? cels[whereami]->equinox_RA : 0;
    if (trackidx >= 0) center_tracked();

    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    luminous_flux = cels[1] ? 0 : 1e10;
    unobscured_luminous_flux = luminous_flux;
    inside_galaxy_idx = -1;
    if (!performance_enabled(3)) for (int index : objects.all) reset_projection(index, cels[index]);
    if (performance_enabled(3)) for (const auto& entry : objects.previous)
    {
        if (entry.first >= 0 && entry.first < ncelobjs && cels[entry.first] == entry.second)
            reset_projection(entry.first, entry.second);
    }
    objects.previous.clear();
    objects.projected.clear();
    objects.bright.clear();
    const bool collect_orbits = performance_enabled(68) && show_orbits && show_localsys;
    objects.orbits_ready = collect_orbits;
    if (collect_orbits) objects.orbits.clear();
    for (int index : objects.candidates)
    {
        i = index;
        if (cels[i]->deleted) continue;
        // Orbit lines can remain visible when their bodies fail later projection filters.
        if (collect_orbits && cels[i]->orbit) objects.orbits.push_back(i);
        if (!performance_enabled(2) && !planetary_system_is_active(cels[i])) continue;
        // From inside a galaxy's disc, it won't do to merely project an ellipse. We wrap a band all the way round with draw_galaxy_band() instead,
        // and this is where it decides. The margin lets the band take over a little sooner, when the galaxy fills most of the view.
        const auto cls = performance_enabled(8) ? objects.classes[i] : cels[i]->typeclass();
        if (cls == class_galaxy)
        {
            double gr = cels[i]->distance * ((Galaxy*)cels[i])->angular_diameter * 0.5;
            if (gr > 0 && cels[i]->tmprel.squared_magnitude() < gr * gr * 1.44)
                inside_galaxy_idx = i;
        }

        if (view_mode == vm_model)
        {
            const auto* host = cels[i]->get_light_center();
            if (!host || !model_stars.count(host->seqno)) continue;
            CelestialLocation relative = cels[i]->location - here;
            cels[i]->tmprel = Point(relative);
        }
        else if (i == whereami && view_mode != vm_system) continue;
        if (isnan(cels[i]->tmprel.x)) continue;
        
        // A galaxy's cenobj is itself. Galaxies get their own visibility test further down, on apparent magnitude, the same way
        // a star out of its visible box would.
        if (view_mode != vm_model && cls == class_star)
        {
            Star* cels_i_star = ((Star*)cels[i]);

            if (cels_i_star
                && cels_i_star->seqno
                && i!=selected && i!=trackidx && i!=whereami && cels_i_star!=mycenobj
                && !cels_i_star->tmp_vis_flag
                && !cels_i_star->is_universally_visible())
            {
                cels[i]->drawnx = cels[i]->drawny = -1e9;
                continue;
            }
        }

        if (performance_enabled(3)) reset_projection(i, cels[i]);
        if (performance_enabled(3)) objects.previous.emplace_back(i, cels[i]);
        objects.projected.push_back(i);
        Point rel = cels[i]->tmprel;
        double relm = rel.magnitude();

        if (view_mode != vm_model && cels[i]->orbit
            && relm > 1e4 * cels[i]->orbit->semimajor_axis * cels[i]->orbit->semimajor_axis * zoom * zoom)
        {
            angular_radius[i] = std::asin(std::clamp(cels[i]->volumetric_mean_radius / fmax(relm, 1e-29), 0.0, 1.0));
            if (angular_radius[i] < 0.01*fiftyseventh)
            {
                cels[i]->drawnx = cels[i]->drawny = -1e9;
                continue;
            }
        }

        rel = to_viewer_plane(rel);

        if (cls == class_planet || cls == class_moon)
        {
            vmag_cache[i] = ((Planet*)cels[i])->viewer_reflectance_magnitude(here);

            double lit = eclipse_illumination(cels[i]);
            if (lit < 1.0) vmag_cache[i] -= log(lit) * invlogmagnbase;
        }
        else if (cls == class_comet) vmag_cache[i] = ((Comet*)cels[i])->viewer_comet_magnitude(here);
        else vmag_cache[i] = cels[i]->viewer_magnitude(here);

        if (!(vmag_cache[i] > -1.5)) objects.bright.push_back(i);
        double brght;

        if (view_mode == vm_horizon)
        {
            if (airy_rock) rel = refract_true_point(rel);

            if (vmag_cache[i] < -10 /* && rel.y >= 0 */)
            {
                brght = global_brightness * pow(magnbase, -vmag_cache[i]);
                float theta = cels[i]->Decl_as_radians(here);

                if (cels[whereami]->typeclass() == class_planet || cels[whereami]->typeclass() == class_moon)
                {
                    // Interpolated twilight values.
                    float theta_deg = theta * fiftyseven, twilight;
                    if (theta_deg >= 6) twilight = 6.0;
                    else if (theta_deg >= 0) twilight = (.24 + 0.96 * theta_deg);
                    else if (theta_deg >= -6) twilight = (.0305 + 0.03491666 * (theta_deg+6));
                    else if (theta_deg >= -12) twilight = (.0029 + 0.0046 * (theta_deg+12));
                    else if (theta_deg >= -18) twilight = (0.00048333333333 * (theta_deg+18));
                    else twilight = 0;

                    double add_flux = brght * (fmax(0, sin(theta)) + 0.01*twilight);
                    if (std::isfinite(add_flux) && cels[i]->type != artificial) unobscured_luminous_flux += add_flux;

                    // Under a solar eclipse.
                    const double kTotalityFloor = 1.2e-3;
                    double obsc = eclipse_obscuration(cels[i]);
                    if (obsc > 0)
                    {
                        add_flux *= fmax(1.0 - obsc, kTotalityFloor);
                        if (obsc > eclipsed_fraction)
                        {
                            eclipsed_fraction = obsc;
                            eclipsed_light = cels[i];
                        }
                    }

                    if (!isnan(add_flux) && !isinf(add_flux) && cels[i]->type != artificial) luminous_flux += add_flux;
                }
            }
        }

        cels[i]->viewrel = rel;

        angular_radius[i] = std::asin(std::clamp(cels[i]->volumetric_mean_radius / fmax(relm, 1e-29), 0.0, 1.0));

        Cartesian2D cart(rel, azimuth+azimuth_correction, altitude, zoom);
        float dx = cart.x * dispcx + dispcx, dy = cart.y * dispcx + dispcy;
        cels[i]->drawnx = cels[i]->drawnxmin = cels[i]->drawnxmax = dx;
        cels[i]->drawny = cels[i]->drawnymin = cels[i]->drawnymax = dy;

        if (dx < 0 || dx >= dispw) continue;
        if (dy < 0 || dy >= disph) continue;
    }

    objects.context = frame_context();
    objects.published = true;
    Planet::reconcile_host_statistics();
    redo_proper_motions = false;
}

static void reconcile_82_eridani_planets()
{
    std::array<Planet*, 3> planets{};
    std::unordered_set<CelestialObject*> excluded;
    const auto prefer = [](const Planet& planet)
    {
        return std::make_tuple(!planet.catalog_candidate, planet.user_edited, !planet.catalog_designation.empty());
    };
    for (int index = 0; cels[index]; ++index)
    {
        auto* object = cels[index];
        if (object->deleted || object->typeclass() != class_planet || !object->orbit || !object->orbit->center
            || object->orbit->center->typeclass() != class_star) continue;
        auto* planet = static_cast<Planet*>(object);
        if (planet->user_added && planet->catalog_designation.empty()) continue;
        if (!CatalogReader::is_82_eridani_host(*static_cast<Star*>(planet->orbit->center))) continue;
        const int slot = CatalogReader::confirmed_82_eridani_orbit(*planet->orbit);
        if (slot < 0) excluded.insert(planet);
        else if (!planets[slot]) planets[slot] = planet;
        else if (prefer(*planet) > prefer(*planets[slot]))
        {
            excluded.insert(planets[slot]);
            planets[slot] = planet;
        }
        else excluded.insert(planet);
    }
    if (excluded.empty()) return;

    for (int index = 0; cels[index]; ++index)
    {
        auto* object = cels[index];
        if (object->deleted) continue;
        auto* ancestor = object;
        for (int depth = 0; ancestor && depth < 64; ++depth)
        {
            if (excluded.count(ancestor))
            {
                object->deleted = true;
                object->onscreen = object->label_shown = false;
                if (object->typeclass() == class_planet && num_planets > 0) --num_planets;
                if (selected == index) selected = -1;
                if (trackidx == index) trackidx = -1;
                if (editidx == index) editidx = -1;
                if (whereami == index)
                {
                    whereami = iamhome == index ? 0 : iamhome;
                    view_mode = vm_spaceship;
                }
                break;
            }
            ancestor = ancestor->orbit ? ancestor->orbit->center : nullptr;
        }
    }
}

void set_center_objects()
{
    mtx.lock();
    loading_msg = std::string("Checking data integrity...");
    mtx.unlock();
    reconcile_82_eridani_planets();

    int i;
    first_letter_index.clear();
    for (i=0; i<36; i++) first_letter_index.push_back(std::vector<CelestialObject*>());

    // Absolute magnitude integrity
    // Codex: LEAVE THIS THE FUCK ALONE unless it has a bug. Then fix the bug. QUIT DELETING MY EDITS.
    for (i=0; cels[i]; i++)
    {
        if (!cels[i]->deleted && (!std::isfinite(cels[i]->absolute_magnitude) || cels[i]->absolute_magnitude > 99))
        {
            cel_obj_class cls = cels[i]->typeclass();
            // Estimate from apparent mag if known
            if (cls == class_star)
            {
                Star *s = (Star*)cels[i];
                if (s->apparent_magnitude < 99 && std::isfinite(s->apparent_magnitude)
                    && s->distance > 0 && std::isfinite(s->distance))
                    s->absolute_magnitude = s->apparent_magnitude - 5 * log10(fmax(AU, s->distance) / (10 * parsec));
                else
                    estimate_catalog_absolute_magnitude(*s);
            }
            
            // Estimate from size and albedo if known
            else if (cls == class_planet || cls == class_moon)
            {
                auto* planet = static_cast<Planet*>(cels[i]);
                const double disc_area = pow(planet->volumetric_mean_radius / earth_radius, 2);
                const double reflected = disc_area * planet->albedo / earth_albedo;
                if (planet->volumetric_mean_radius > 0 && reflected > 0 && std::isfinite(reflected))
                    planet->absolute_magnitude = earth_absmag - log(reflected) / log(magnbase);
            }

            // If still no good, give up.
            if ((!std::isfinite(cels[i]->absolute_magnitude) || cels[i]->absolute_magnitude > 99)
                && !(cls == class_star && cels[i]->absolute_magnitude == 1e29))
                cels[i]->absolute_magnitude = 99;
        }
    }

    // Emptied for the same reason as the letter buckets above: this pass rebuilds both indices
    // from the whole array, and it runs more than once -- loading a universe file calls it, and
    // then the end of the startup sequence calls it again. Left uncleared, every star in every
    // constellation was listed twice over after a universe file was loaded on the command line.
    constellation_index.clear();
    for (i=0; cels[i]; i++)
    {
        if (cels[i]->deleted) continue;

        // Center of each star system
        if (!cels[i]->cenobj) cels[i]->cenobj = cels[i];

        // Orbit integrity check
        if (cels[i]->orbit && cels[i]->orbit->center == cels[i])
        {
            delete cels[i]->orbit;
            cels[i]->orbit = nullptr;
        }

        cel_obj_class cls = cels[i]->typeclass();

        if (cls == class_moon && cels[i]->volumetric_mean_radius < 0.1*((Moon*)cels[i])->height)
        {
            Moon *m = (Moon*)cels[i];
            m->volumetric_mean_radius = 0.5 * pow(m->depth * m->width * m->height, 1.0/3.0);
        }

        // Multiple star integrity
        if (cls == class_star)
        {
            Star *s = (Star*)cels[i];
            if (s->multisys)
            {
                char comp = s->multisys->is_member(s);
                if (comp == 'A' && !s->alienorumid.empty())
                    assign_catalog_component_ids(*s);
                if (comp > 'A' || s->multisys->num_members() > 1)
                {
                    if (comp)
                    {
                        // Only force "<primary base> <letter>" when this star's current name is
                        // empty or already just the primary's base name -- never when it already
                        // reads differently (e.g. Zeta 1/2 Reticuli, each with its own Bayer name).
                        Star *primary = s->multisys->get_member('A');
                        if (!s->has_custom_name && primary && primary != s)
                        {
                            std::string base = lop_component(primary->name);
                            std::string current = trim(lop_component(s->name));
                            if (!current.size() || current == base)
                            {
                                strcpy(s->name, (base + std::string(" ") + std::string(1, comp)).c_str());
                                s->namelen = strlen(s->name);
                            }
                        }
                    }
                    else
                    {
                        s->set_component(s->multisys->next_available(), s);
                        Star* primary = s->multisys->get_member('A');
                        if (primary && !primary->deleted && !primary->alienorumid.empty())
                            assign_catalog_component_ids(*primary);
                    }
                }
            }
        }

        // System center integrity
        int hops = 0;
        while (cels[i]->cenobj->orbit && cels[i]->cenobj->orbit->center && cels[i]->cenobj->orbit->center->typeclass() != class_galaxy)
        {
            // Detect circular references.
            if (cels[i]->cenobj->orbit->center == cels[i])
            {
                hops++;
                if (hops > MAX_CELOBJS)
                {
                    cels[i]->cenobj = cels[i];
                    std::cerr << "Circular cenobj refrence for " << cels[i]->name << std::endl;
                    break;
                }
                bool cels_i_is_true_center = (cels[i]->seqno < cels[i]->cenobj->seqno);
                bool ct = compare_types(cels[i]->cenobj->type, cels[i]->type);
                if (ct && cels[i]->type != cels[i]->cenobj->type) cels_i_is_true_center = true;
                else if (!ct) cels_i_is_true_center = false;
                else if (cels[i]->absolute_magnitude < cels[i]->cenobj->absolute_magnitude) cels_i_is_true_center = true;
                else if (cels[i]->absolute_magnitude > cels[i]->cenobj->absolute_magnitude) cels_i_is_true_center = false;

                if (cels_i_is_true_center)
                {
                    cels[i]->cenobj = cels[i];
                    delete cels[i]->orbit;
                    cels[i]->orbit = nullptr;
                }
                else
                {
                    cels[i]->cenobj->cenobj = cels[i]->cenobj;
                    delete cels[i]->cenobj->orbit;
                    cels[i]->cenobj->orbit = nullptr;
                }
                break;
            }
            cels[i]->cenobj = cels[i]->cenobj->orbit->center;
            if (cels[i]->cenobj->orbit && cels[i]->cenobj->orbit->center == cels[i]->cenobj) cels[i]->cenobj->orbit = nullptr;
        }

        if (cels[i]->type == star)
        {
            Star *s = (Star*)cels[i];
            s->update_location(simnow);
            reconcile_catalog_companion_photometry(*s);
        }
        else if (cels[i]->orbit)
        {
            if (cels[i]->typeclass() == class_planet) ((Planet*)cels[i])->update_location(simnow);
            else if (cels[i]->typeclass() == class_moon) ((Moon*)cels[i])->update_location(simnow);
            else if (cels[i]->typeclass() == class_satellite) ((Satellite*)cels[i])->update_location(simnow);
        }

        // Name and constellation indices
        char c = cels[i]->name[0];
        bool is_HD;
        if (c == 'H' && cels[i]->name[1] == 'D')
        {
            int hdno = atoi(&cels[i]->name[2]);
            is_HD = (hdno && hdcache && hdcache[hdno]);
        }
        else is_HD = false;
        if (!is_HD)
        {
            if (c >= '0' && c <= '9') c -= '0';
            else if (c >= 'A' && c <= 'Z') c = c - 'A' + 10;
            else if (c >= 'a' && c <= 'z') c = c - 'a' + 10;
            if (c >= 0 && c < 36) first_letter_index[c].push_back(cels[i]);
        }

        if (cels[i]->typeclass() == class_star)
        {
            Star *s = (Star*)cels[i];
            if (strlen(s->constellation))
            {
                constellation_index[std::string(s->constellation)].push_back(cels[i]);
            }

            if (s->orbit && s->orbit->center && !compare_types(s->orbit->center->type, s->type))
            {
                delete s->orbit;
                s->orbit = nullptr;
                s->cenobj = s;
            }

            if (!s->BV_color && !s->UB_color)
            {
                s->estimate_BV();
                s->estimate_UB();
            }
        }

        if (!cels[i]->user_edited || cels[i]->user_added) cels[i]->origname = cels[i]->name;
        if (cels[i]->orbit && cels[i]->orbit->center) cels[i]->origcenname = cels[i]->orbit->center->name;
    }

    invalidate_frame_objects();
    Planet::rebuild_host_statistics();
    ((Star*)cels[0])->make_universally_visible();

    if (showfails)
    {
        // Compare settled intrinsic magnitudes after all components adopt their system distance.
        for (int index = 0; cels[index]; index++)
        {
            if (cels[index]->deleted || cels[index]->typeclass() != class_star) continue;
            Star *primary = static_cast<Star*>(cels[index]);
            if (!primary->multisys || primary->multisys->get_member('A') != primary ||
                !std::isfinite(primary->absolute_magnitude) || primary->absolute_magnitude >= 1e28) continue;
            Star *brightest = primary;
            for (char component = 'B'; component <= 'Z'; component++)
            {
                Star *member = primary->multisys->get_member(component);
                if (member && !member->deleted && std::isfinite(member->absolute_magnitude) &&
                    member->absolute_magnitude < brightest->absolute_magnitude) brightest = member;
            }
            if (brightest != primary)
            {
                std::cerr << "Primary fainter than companion: "
                    << primary->name << " ( " << primary->spectral_type << " " << primary->absolute_magnitude << ") vs. "
                    << brightest->name << " ( " << brightest->spectral_type << " " << brightest->absolute_magnitude << ")." << std::endl;
            }
        }
    }

    #if 0
    #ifdef DEBUG
    // Test a sample constellation.
    const char* test_cons = "UMa";
    int n = constellation_index[test_cons].size();
    for (i=0; i<n; i++)
    {
        Star *s = (Star*)constellation_index[test_cons][i];
        std::cout << s->Bayer << " " << s->name << std::endl << std::flush;
    }
    #endif
    #endif
}
