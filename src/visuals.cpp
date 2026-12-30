#include "performance_options.h"
#include "classes/galaxygeometry.h"
#include "classes/serial.h"
#include "classes/browncolor.h"
#include "classes/mdwarfcolor.h"
#include "classes/grounddetail.h"
#include "classes/surfacerefraction.h"
#include "classes/systemviewcamera.h"

#include "globals.h"
#include "visuals.h"
#include "housekeeping.h"
#include "loaders.h"
#include "sphere_impostor.h"
#include "gputex.h"
#include "sunclock_gpu.h"
#include "horizon_ground_gpu.h"
#include "horizon_performance.h"
#include "scenery_gpu.h"
#include "plantmesh_gpu.h"
#include "classes/plantform.h"
#include "horizon_terrain_gpu.h"
#include "horizon_mesh_gpu.h"
#include "classes/clouds_gpu.h"
#include "classes/cloudlighting.h"
#include "classes/precipitationcache.h"
#include "classes/pressurehaze.h"
#include "classes/exocons.h"
#include "classes/surfacescatter.h"
#include "classes/scenerydraw.h"
#include "classes/sceneryorder.h"
#include "classes/rockmeshcache.h"
#include "classes/waveboundsoptions.h"
#include "classes/lavastatic.h"
#include "classes/constellationcache.h"
#include "classes/surfacecache.h"
#include "classes/surfaceprefetch.h"
#include "classes/localsurfacetile.h"
#include "classes/horizonbackground.h"
#include "classes/framescratch.h"
#include "classes/surfacebiomes.h"
#include "classes/surfacenavigation.h"
#include "classes/horizonterrain.h"
#include "classes/horizonquality.h"
#include "classes/distantskyline.h"
#include "classes/terrainlighting.h"
#include "classes/wdcolor.h"
#include "classes/wdlimb.h"
#include <tuple>
#include <optional>
#include <unordered_map>

#include "debris_disks.h"
using namespace alienorum;
bool horizon_terrain_cpu_reference = false;
bool horizon_background_cpu_reference = false;
bool scenery_cpu_reference = false;
bool water_cpu_reference = false;
double horizon_ground_motion_budget_ms = 20;
static size_t scenery_projection_hits = 0;
size_t scenery_projection_cache_hits() { return scenery_projection_hits; }
static LocalSurfaceTile local_surface_tile;
static bool local_surface_tile_active = false;
size_t local_surface_tile_sample_count() { return local_surface_tile_active ? local_surface_tile.sample_count() : 0; }
static SurfacePrefetchQueue surface_prefetch;
bool surface_prefetch_pending() { return performance_enabled(36) && surface_prefetch.queued(); }
size_t prefetch_surface_tiles(double milliseconds)
{
    if (!(milliseconds > 0) || !std::isfinite(milliseconds)) return 0;
    return performance_enabled(36) ? surface_prefetch.run_for(std::min(SURFACE_PREFETCH_BUDGET_MS, milliseconds)) : 0;
}
static HorizonWaterStats water_stats;
static HorizonTerrainLodStats terrain_lod_stats;
const HorizonTerrainLodStats& horizon_terrain_lod_stats() { return terrain_lod_stats; }
const HorizonWaterStats& horizon_water_stats() { return water_stats; }

double jay, appmag, bloomrad, flare, theta, lmasslim, hz_y;
ImVec2 xycoord;
ImFont *global_font = nullptr, *Greek_font = nullptr;
const char *Greek_symbol_mapping = "abgdezhuiklmnqoprstyfxjv";

static bool label_on_screen(const ImVec2 &position, const ImVec2 &size)
{
    return std::isfinite(position.x) && std::isfinite(position.y)
        && std::isfinite(size.x) && std::isfinite(size.y) && size.x > 0 && size.y > 0
        && position.x < dispcx * 2 && position.y < dispcy * 2
        && position.x + size.x > 0 && position.y + size.y > 0;
}

static ImVec2 label_size(const DrawLabel &label)
{
    ImFont *font = label.font ? label.font : ImGui::GetFont();
    const float size = label.fontsz == 0 ? ImGui::GetFontSize() : static_cast<float>(label.fontsz);
    if (!std::isfinite(size) || size <= 0) return ImVec2(0, 0);
    return font->CalcTextSizeA(size, std::numeric_limits<float>::max(), 0, label.text.c_str());
}

static bool projected_position_available(float x, float y)
{
    // Offscreen endpoints can still form a visible line; only reject missing
    // coordinates and the projection's behind-camera sentinel.
    return std::isfinite(x) && std::isfinite(y)
        && !(x == -1e9f && y == -1e9f) && !(x < -1e28f && y < -1e28f);
}

static bool is_observing_object(const CelestialObject* object)
{
    return view_mode != vm_system && view_mode != vm_model && cels && whereami >= 0 && whereami < ncelobjs
        && object == cels[whereami];
}

struct ReferenceHorizon
{
    double radius, lift;

    double elevation() const
    {
        const double eye_height = fmax(0.01, viewer_eye_height);
        return lift - (radius > 0 ? acos(radius / (radius + eye_height)) : 0.0);
    }
};

static ReferenceHorizon reference_horizon(CelestialObject* body)
{
    const auto cls = body->typeclass();
    const double lift = (cls == class_planet || cls == class_moon) && !uses_gaseous_map(body->type)
        ? static_cast<Planet*>(body)->atmospheric_horizon_lift() : 0.0;
    double radius = body->get_equatorial_radius();
    if (radius <= 0) radius = body->volumetric_mean_radius;
    return {radius, lift};
}

static bool has_mapped_horizon(const CelestialObject* body)
{
    if (!horizon_distant_terrain || !show_terrain || !body || uses_gaseous_map(body->type)
        || !body->surf_map || !body->surf_map->is_complete() || !body->surf_map->has_bump_data()) return false;
    Map* map = body->surf_map;
    if (map->has_calibrated_bump() || body->has_real_maps) return true;
    const double radius = body->volumetric_mean_radius;
    if (!(radius > 0)) return false;
    if (map->procedurally_generated && radius < 100000) return true;
    const double step = std::min(1.0 / radius, .001);
    const double north = std::min(half_pi, viewer_lat + step);
    const double south = std::max(-half_pi, viewer_lat - step);
    const double east_step = step / std::max(.001, fabs(cos(viewer_lat)));
    const double dy = map->elevation_at_bilinear(north, viewer_lon) - map->elevation_at_bilinear(south, viewer_lon);
    const double dx = map->elevation_at_bilinear(viewer_lat, viewer_lon + east_step)
        - map->elevation_at_bilinear(viewer_lat, viewer_lon - east_step);
    return hypot(dx, dy) > 2 * step * radius * tan(4.0 * fiftyseventh);
}

static bool exclude_observing_object(CelestialObject *object)
{
    if (!is_observing_object(object)) return false;
    object->onscreen = false;
    object->label_shown = false;
    object->drawnx = object->drawny = object->drawnxmin = object->drawnxmax
        = object->drawnymin = object->drawnymax = -1e9;
    return true;
}

static bool label_screen_position(const CelestialObject* object, double& x, double& y)
{
    x = object->drawnx;
    y = object->drawny;
    if (std::isfinite(x) && std::isfinite(y) && x > -1e8 && y > -1e8) return true;
    if (view_mode == vm_system || view_mode == vm_model || !object->tmprel.squared_magnitude()) return false;
    Point rel = to_viewer_plane(object->tmprel);
    if (view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type)
        && static_cast<Planet*>(cels[whereami])->get_surface_pressure()) rel = refract_true_point(rel);
    Cartesian2D projected(rel, azimuth + azimuth_correction, altitude, zoom);
    if (projected.x < -1e4 || projected.y < -1e4) return false;
    x = dispcx + projected.x*dispcx;
    y = dispcy + projected.y*dispcx;
    return std::isfinite(x) && std::isfinite(y);
}

static constexpr double object_label_separation = 5.0;

static std::optional<bool> label_pair_resolved(const CelestialObject* object, const CelestialObject* parent)
{
    // The observing body has no sky dot with which another object's label could merge.
    if (is_observing_object(object) || is_observing_object(parent)) return true;
    double x, y, parent_x, parent_y;
    if (!label_screen_position(object, x, y) || !label_screen_position(parent, parent_x, parent_y))
        return std::nullopt;
    const double dx = x-parent_x, dy = y-parent_y;
    return dx*dx+dy*dy >= object_label_separation * object_label_separation;
}

static bool moon_label_separated(const CelestialObject* object)
{
    if (object->typeclass() != class_moon) return true;
    const CelestialObject* parent = object->orbit ? object->orbit->center : nullptr;
    if (!parent || parent->deleted) return false;
    return label_pair_resolved(object, parent).value_or(false);
}

Star* stellar_display_target(Star* component)
{
    if (!component || !component->multisys) return component;
    Star* primary = component->multisys->get_member('A');
    if (!primary || primary->deleted) return component;
    Star* target = component;
    // Follow physical parents so an unresolved inner pair can retain its resolved outer identity.
    for (int depth = 0; target != primary && depth < 26; ++depth)
    {
        Star* parent = primary;
        if (target->orbit && target->orbit->center && target->orbit->center->typeclass() == class_star)
        {
            Star* center_star = static_cast<Star*>(target->orbit->center);
            if (center_star->multisys == component->multisys) parent = center_star;
        }
        if (parent == target || parent->deleted) return target;
        if (label_pair_resolved(target, parent).value_or(true)) return target;
        target = parent;
    }
    return target;
}

static bool model_object_resolved(CelestialObject* object)
{
    const auto* parent = object->orbit ? object->orbit->center : nullptr;
    if (parent && !parent->deleted && !label_pair_resolved(object, parent).value_or(true)) return false;
    if (object->typeclass() != class_star) return true;
    auto* star = static_cast<Star*>(object);
    return stellar_display_target(star) == star;
}

void draw_ra_dec_lines()
{
    ImGuiIO& io = ImGui::GetIO();
    if (!cels[1]) return;
    if (view_mode == vm_system || view_mode == vm_model) return;
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    int i, j;
    Cartesian2D prev, zdes;
    ImU32 gc = Color::adjust_alpha(global_style.grid_color, 0.1);
    ImU32 gcb = Color::adjust_alpha(global_style.grid_color_brighter, 0.15);
    ImU32 ec = Color::adjust_alpha(global_style.ecliptic_color, 0.25);
    double node = (whereami >= 0) ? cels[whereami]->equinox_RA : 0;
    myeq = (whereami >= 0) ? cels[whereami]->equinox_RA : 0;
    npaz = (view_mode == vm_horizon) ? fmod(npdummy.RA_as_radians(here, myeq), _pi*2) : 0;
    bool prev_valid = false;
    int jstart = (view_mode == vm_skymap) ? -90 : -80;
    int jend = -jstart;
    bool is_sat = (whereami>0) && (cels[whereami]->typeclass() == class_satellite);
    Rotation ra_dec_plane = (whereami>0) ? (is_sat
            ? cels[whereami]->location.orbital_plane
            : cels[whereami]->location.equatorial_plane)
        : here.equatorial_plane;

    const auto valid_grid_projection = [](const Cartesian2D& point)
    {
        return std::abs(point.x) < 1e4 && std::abs(point.y) < 1e4;
    };

    // RA and Dec lines.
    for (i=0; i<24; i++)
    {
        prev_valid = false;
        for (j=jstart; j<=jend; j+=10)
        {
            Point jadolzhnaperejexatdoma = Point::from_ra_dec(fiftyseventh * i * 15, fiftyseventh * j, 5, node);
            if (view_mode == vm_horizon || is_sat)
            {
                jadolzhnaperejexatdoma = rotate3D(jadolzhnaperejexatdoma, center, ra_dec_plane.v, -ra_dec_plane.a);
                jadolzhnaperejexatdoma = to_viewer_plane(jadolzhnaperejexatdoma, 1);
                jadolzhnaperejexatdoma = rotate3D(jadolzhnaperejexatdoma, center, yaxis, -azimuth_correction);
            }
            if (airy_rock) jadolzhnaperejexatdoma = refract_true_point(jadolzhnaperejexatdoma);
            zdes = Cartesian2D(jadolzhnaperejexatdoma, azimuth, altitude, zoom);
            if (!valid_grid_projection(zdes))
            {
                prev_valid = false;
                continue;
            }

            if (j > jstart)
            {
                int dx1 = dispcx + zdes.x * dispcx,
                    dy1 = dispcy + zdes.y * dispcx,
                    dx2 = dispcx + prev.x * dispcx,
                    dy2 = dispcy + prev.y * dispcx;

                if (dx1 < -33554432 || dy1 < -33554432 || dx2 < -33554432 || dy2 < -33554432) continue;

                ImVec2 destart(dx1, dy1), deend(dx2, dy2);

                // if (distance(destart, deend) > 500) std::cout << "Dec gridline from " << dx1 << "," << dy1 << " to " << dx2 << "," << dy2 << std::endl;

                if (prev_valid)
                {
                    wrapped_line(destart, deend, gc, 1.1, io);
                }
            }

            prev = zdes;
            prev_valid = true;
        }
    }

    for (j=jstart; j <= jend; j+=10)
    {
        prev_valid = false;
        for (i=0; i<=360; i++)
        {
            Point umenjanetdeneg = Point::from_ra_dec(fiftyseventh * i, fiftyseventh * j, 5, node);
            if (view_mode == vm_horizon || is_sat)
            {
                umenjanetdeneg = rotate3D(umenjanetdeneg, center, ra_dec_plane.v, -ra_dec_plane.a);
                umenjanetdeneg = to_viewer_plane(umenjanetdeneg, 1);
                umenjanetdeneg = rotate3D(umenjanetdeneg, center, yaxis, -azimuth_correction);
            }
            if (airy_rock) umenjanetdeneg = refract_true_point(umenjanetdeneg);
            zdes = Cartesian2D(umenjanetdeneg, azimuth, altitude, zoom);
            if (!valid_grid_projection(zdes))
            {
                prev_valid = false;
                continue;
            }

            if (i)
            {
                int dx1 = dispcx + zdes.x * dispcx,
                    dy1 = dispcy + zdes.y * dispcx,
                    dx2 = dispcx + prev.x * dispcx,
                    dy2 = dispcy + prev.y * dispcx;

                if (dx1 < -33554432 || dy1 < -33554432 || dx2 < -33554432 || dy2 < -33554432) continue;

                ImVec2 rastart(dx1, dy1), raend(dx2, dy2);

                // if (distance(rastart, raend) > 500) std::cout << "RA gridline from " << dx1 << "," << dy1 << " to " << dx2 << "," << dy2 << std::endl;

                if (prev_valid)
                {
                    wrapped_line(rastart, raend, j ? gc : gcb, 1.1, io);
                }
            }

            prev = zdes;
            prev_valid = true;
        }
    }

    // Ecliptic
    if (whereami >= 0 && (cels[whereami]->typeclass() == class_planet))
    {
        prev_valid = false;
        for (i=0; i<=360; i++)
        {
            Point pt = Point::from_ra_dec(fiftyseventh * i, 0, AU);
            pt = rotate3D(pt, center, here.orbital_plane.v, -here.orbital_plane.a);
            pt = to_viewer_plane(pt);
            if (airy_rock) pt = refract_true_point(pt);

            zdes = Cartesian2D(pt, azimuth+azimuth_correction, altitude, zoom);

            if (!valid_grid_projection(zdes))
            {
                prev_valid = false;
                continue;
            }

            if (airy_rock && pt.y<0)
            {
                prev = zdes;
                prev_valid = true;
                continue;
            }

            if (i & 1)
            {
                int dx1 = dispcx + zdes.x * dispcx,
                    dy1 = dispcy + zdes.y * dispcx,
                    dx2 = dispcx + prev.x * dispcx,
                    dy2 = dispcy + prev.y * dispcx;

                if (prev_valid)
                wrapped_line(ImVec2(dx1, dy1), ImVec2(dx2, dy2), ec, 1.1, io);
            }

            prev = zdes;
            prev_valid = true;
        }
    }
}

double sphresolution = 0.1;
bool bugged = false;

// ---- Eclipses ------------------------------------------------------------------------------
//
// Any solid body between another body and their shared star throws a shadow onto it: a moon's
// shadow crossing its planet, a planet's shadow swallowing its moon, one moon's shadow on
// another. Which of the two is the "eclipse" and which the "transit" is only a matter of where
// the viewer stands, so nothing here distinguishes them -- both are the same geometry, and the
// shader (see sphere_impostor.cpp) resolves it per pixel by asking how much of the star's disc
// the caster hides as seen from that exact point of the surface.
//
// The candidate list exists because the search would otherwise have to run over `cels`, which
// holds up to MAX_CELOBJS entries (star catalogs, and with astorb loaded, a great many minor
// planets) -- for every disc, every frame. Rebuilt once per frame by refresh_eclipse_casters()
// at the top of draw_objects(); draw_sphere_gpu() then only walks this much shorter list, and
// rejects everything outside the object's own system on a single pointer comparison.
static double observer_pressure(Planet* planet)
{
    if (view_mode == vm_horizon && whereami >= 0 && cels[whereami] == planet)
        return planet->observer_atmosphere(viewer_eye_height).pressure_pa;
    return planet->get_surface_pressure();
}

// Defined further down, with the rest of the atmosphere code: both an eclipse's copper light
// and a planet's own glowing limb are colored from a world's air.
static void atmosphere_colors(Planet *pl, double out_high[3], double out_low[3], double out_umbra[3], bool external_view = false);

// Brightness of the light an Earth-thick atmosphere refracts into its own shadow, as a fraction
// of direct sunlight -- see the shader's UMBRA_REFRACTION comment for why this is a legibility
// figure rather than the photometric one (a totally eclipsed Moon really is some ten thousand
// times fainter than a full one, which on an unexposed screen is no color at all).
static const double kUmbraLight = 0.15;

// How far out the limb glow is drawn, in pressure scale heights. Air thins exponentially and
// never actually stops, so this is a choice about where it stops being worth drawing: six scale
// heights leaves about a quarter of a percent of the surface density, which is roughly where a
// real limb fades out of a photograph. It also sets how far the impostor's bounding quad has to
// grow (see queue_sphere_impostor), so raising it is not free.
static const double kAtmosphereScaleHeights = 6.0;

// How much air light is reckoned to have crossed when it comes to us *through* a world's
// atmosphere rather than off the top of it -- and so how much of its blue was taken out on the
// way, which is to say how red the copper gets. Raise it for a deeper, more saturated red on a
// backlit limb and in an eclipse's umbra, lower it toward a pale amber. Scaled per world by its
// own surface pressure below, so this is the figure for an Earth-thick atmosphere.
//
// Its companion knob is ATM_REDDEN_PHASE in sphere_impostor.cpp, which decides *when* through
// the phases the reddening arrives rather than how far it goes.
static const double kAtmosphereOpticalDepth = 3.0;

struct EclipseCandidate
{
    CelestialObject *obj;
    CelestialObject *lightcen;      // resolved once per frame here rather than per receiver
    double radius;
};
static std::vector<EclipseCandidate> eclipse_candidates;
static bool eclipse_candidate_order_valid = false;

CelestialObject *eclipsed_light = nullptr;
double eclipsed_fraction = 0;
double unobscured_luminous_flux = 0;

static double atmospheric_daylight()
{
    // Apply eclipse attenuation after the daylight response curve, so bright
    // stars cannot keep airlight saturated when their discs are obscured.
    const double flux = std::max(0.0, luminous_flux);
    const double full_flux = std::max(flux, unobscured_luminous_flux);
    const double transmission = full_flux > 0 ? flux / full_flux : 1;
    return std::min(1.0, pow(full_flux * 2.5e-11, 1.0 / 5.5)) * transmission;
}

// Fraction of one disc hidden behind another, both as angles seen from the same point: R is the
// light source's angular radius, r the occulter's, d the angle between their centers. This is
// the same circle-circle intersection the impostor's fragment shader runs per pixel (see
// disc_overlap() in sphere_impostor.cpp) -- deliberately, since the two have to agree: the
// shader decides how dark a patch of a distant planet goes, this decides how dark the sky goes
// for someone standing under it, and a difference between them would show up as a shadow on the
// ground that does not match the sky above it. The formula lives twice because one copy has to
// be GLSL and the other C++; if either is ever corrected, correct both.
static double cpu_disc_overlap(double R, double r, double d)
{
    if (R <= 0) return 0;
    if (d >= R + r) return 0;                       // no contact
    if (d <= r - R) return 1;                       // totality
    if (d <= R - r) return (r*r)/(R*R);             // annular: the occulter cannot cover it all
    // atan2 rather than acos for both angles, matching the shader's copy line for line -- and for
    // the same reason, which is spelled out there: with a caster far larger than the light source
    // (a planet's shadow on its own moon, where the two differ by a factor of a few hundred) the
    // cosine acos would be handed sits a few parts in a million from 1.0 across the entire
    // penumbra, and acos is vertical there. Double precision hides that here where single does
    // not, but the two have to agree pixel for pixel, so they are written the same way.
    double d2 = d*d, R2 = R*R, r2 = r*r;
    double lens = 0.5*sqrt(fmax(0.0, (R + r - d)*(d + r - R)*(d - r + R)*(d + r + R)));
    double a1 = atan2(2*lens, d2 + r2 - R2);
    double a2 = atan2(2*lens, d2 + R2 - r2);
    return fmin(1.0, fmax(0.0, (r2*a1 + R2*a2 - lens)/(_pi*R2)));
}

double eclipse_obscuration(CelestialObject *light)
{
    if (!light || eclipse_candidates.empty()) return 0;

    double d_light = light->tmprel.magnitude();
    double r_light = light->get_equatorial_radius();
    if (d_light <= 0 || r_light <= 0) return 0;

    double light_ang = asin(fmin(1.0, r_light / d_light));
    Point lhat = light->tmprel * (1.0 / d_light);

    double worst = 0;
    for (const EclipseCandidate &cand : eclipse_candidates)
    {
        if (cand.obj == light) continue;
        // The world under the observer's feet is skipped: it hides the sun for half of every
        // day and that is called night, not an eclipse -- the sin(altitude) term in the
        // daylight computation already says so, and counting it here would say it twice.
        if (whereami >= 0 && cand.obj == cels[whereami]) continue;

        double dist = cand.obj->tmprel.magnitude();
        if (dist <= 0 || dist >= d_light) continue;         // has to be between us and the light

        double ang = asin(fmin(1.0, cand.radius / dist));
        double cosine = (cand.obj->tmprel.x*lhat.x + cand.obj->tmprel.y*lhat.y + cand.obj->tmprel.z*lhat.z) / dist;
        double sep = acos(fmin(1.0, fmax(-1.0, cosine)));
        // Deepest occulter rather than the sum, for the same reason the shader takes the deepest
        // of its casters: two bodies in front of the same sun would be hiding overlapping parts
        // of one disc, and adding them would count the overlap twice.
        worst = fmax(worst, cpu_disc_overlap(light_ang, ang, sep));
    }
    return worst;
}

// The stretch of eclipse_candidates belonging to one light source, as a half-open [begin, end).
// The list is kept sorted by lightcen (see refresh_eclipse_casters) so that this is two binary
// searches rather than a walk: with an exoplanet catalog loaded the candidate list runs to
// thousands of bodies, all but a handful of them orbiting stars that have nothing to do with the
// one being asked about, and both the per-disc caster search and the per-body magnitude test ask
// this question for every object they touch.
static void candidates_for_light(CelestialObject *lightcen, int &begin, int &end)
{
    auto lo = std::lower_bound(eclipse_candidates.begin(), eclipse_candidates.end(), lightcen,
        [](const EclipseCandidate &a, CelestialObject *key) { return a.lightcen < key; });
    auto hi = std::upper_bound(lo, eclipse_candidates.end(), lightcen,
        [](CelestialObject *key, const EclipseCandidate &a) { return key < a.lightcen; });
    begin = (int)(lo - eclipse_candidates.begin());
    end   = (int)(hi - eclipse_candidates.begin());
}

// ---- Shadows in the system frame ---------------------------------------------------------
//
// Two things here have to know where a shadow falls without reference to where anyone is
// watching from: the sun clock, which shades a whole world's map by where its light is landing,
// and the apparent magnitude of a body too far off to be more than a dot (eclipse_illumination()
// below). Everything else in this file works from tmprel, positions relative to the observer --
// but a shadow is thrown between two bodies and cares nothing for who is looking, so these take
// local_position throughout, the frame the sun clock's surface points are already built in (see
// draw_sunclock: `land += cel->location.local_position`).
//
// On the sun clock's scale an eclipse gets drawn as what it actually is: a small dark spot
// crossing the daylit side at a thousand-odd kilometres an hour, ringed by the much wider, much
// softer penumbra. That shape comes out of the same disc-overlap arithmetic as everywhere else,
// asked separately for each point of the map rather than once for the planet.
struct ShadowCaster
{
    CelestialObject *obj;           // kept so callers can ask what the shadow is being thrown by
    Point center;
    double radius;
};

// Bodies whose shadow could touch this world at all, found once per frame so the per-pixel loop
// below can skip the whole question the overwhelming majority of the time -- and, when there is
// an eclipse, usually has exactly one body to consider.
static int gather_shadow_casters(CelestialObject *cel, CelestialObject *lightcen,
    ShadowCaster *out, int maxn)
{
    if (!cel || !lightcen || lightcen == cel) return 0;

    Point cpos = cel->location.local_position;
    Point to_light = lightcen->location.local_position - cpos;
    double d_light = to_light.magnitude();
    double r_light = lightcen->get_equatorial_radius();
    if (d_light <= 0 || r_light <= 0) return 0;

    double light_ang = asin(fmin(1.0, r_light / d_light));
    Point lhat = to_light * (1.0 / d_light);
    double bounding_r = cel->get_equatorial_radius();

    int lo, hi;
    candidates_for_light(lightcen, lo, hi);

    int n = 0;
    for (int c = lo; c < hi; c++)
    {
        const EclipseCandidate &cand = eclipse_candidates[c];
        if (cand.obj == cel || cand.obj == lightcen) continue;

        Point rel = cand.obj->location.local_position - cpos;
        double along = rel.x*lhat.x + rel.y*lhat.y + rel.z*lhat.z;
        if (along <= 0) continue;                       // casts its shadow away from us

        Point perp = rel - lhat*along;
        double h = perp.magnitude();
        // Same reach test as the disc path: the caster's own width, plus how far the penumbra has
        // spread over the distance travelled, plus the target's own radius since the shadow only
        // has to reach some part of it.
        if (h >= cand.radius + along*tan(light_ang) + bounding_r) continue;

        if (n < maxn) out[n++] = { cand.obj, cand.obj->location.local_position, cand.radius };
    }
    return n;
}

// Fraction of the light source hidden as seen from one point in space -- one point of a map for
// the sun clock, one sample of a body's cross-section for the magnitude below.
// Taken by value, not by const reference: Point's own arithmetic operators are not const-
// qualified, so a const Point cannot be subtracted from anything. Same convention as
// find_3D_angle() and the rest of point.cpp's interface.
static double point_obscuration(Point surface, Point lightpos, double light_r,
    ShadowCaster *casters, int n)
{
    Point to_light = lightpos - surface;
    double d_light = to_light.magnitude();
    if (d_light <= 0 || light_r <= 0) return 0;

    double light_ang = asin(fmin(1.0, light_r / d_light));
    double inv = 1.0 / d_light;
    double lx = to_light.x*inv, ly = to_light.y*inv, lz = to_light.z*inv;

    double worst = 0;
    for (int i = 0; i < n; i++)
    {
        Point rel = casters[i].center - surface;
        double dist = rel.magnitude();
        if (dist <= 0) continue;
        double ang = asin(fmin(1.0, casters[i].radius / dist));
        double cosine = (rel.x*lx + rel.y*ly + rel.z*lz) / dist;
        double sep = acos(fmin(1.0, fmax(-1.0, cosine)));
        worst = fmax(worst, cpu_disc_overlap(light_ang, ang, sep));
    }
    return worst;
}

// ---- Eclipses seen from far off ------------------------------------------------------------
//
// A body small enough on screen to be a dot has no surface to shade, but it still goes dark when
// it walks into somebody's shadow, and the only number a dot has to say so with is its apparent
// magnitude. This is what makes a moon of Jupiter blink out as it crosses behind its planet, and
// what takes the glare off the full Moon halfway through a lunar eclipse.
//
// What separates this from eclipse_obscuration(), which asks the same question on the observer's
// behalf, is that a magnitude measures *total* light. So the answer cannot be the obscuration at
// one point; it has to be averaged over the whole cross-section the body turns toward its star,
// and that average is the entire difference between the two eclipses of the Earth-Moon pair.
// Earth's shadow is far wider than the Moon and takes essentially all of its light: the Moon
// falls from magnitude -12.7 to somewhere around zero, which is a dull copper dot with no flare
// left on it at all. The Moon's shadow on Earth is a spot a hundred kilometres wide on a disc
// twelve thousand across; it can never cost Earth more than the few percent of the sunbeam the
// Moon's own disc intercepts, which is a couple hundredths of a magnitude -- nothing. Sampling
// the cross-section rather than the center is what gets both of those right from one rule.

// Sunlight that a world's own air refracts into its shadow, as a fraction of what falls outside
// it. Unlike kUmbraLight further up -- which is a legibility figure, chosen so that an eclipsed
// surface stays visible on a screen -- this one is meant to be the photometry, because a
// magnitude is a measurement and reads as wrong if it is not. A totally eclipsed Moon lands
// between about magnitude -1 and +1 against the -12.7 of a full one, so the light reaching it is
// down by some twelve or thirteen magnitudes. This figure is scaled by how much air the caster
// actually has (see umbra_flux below), and 1e-5 is what puts Earth's own atmosphere, at its one
// bar, in the middle of that range. Turn it down for darker eclipses -- they genuinely vary, and
// a stratosphere full of volcanic dust has taken the Moon to +4 -- and up for brighter ones.
static const double kUmbraFluxFraction = 1e-5;

// How the cross-section gets sampled: rings of points spread so that each stands for an equal
// share of the area, since each equal patch of that disc intercepts an equal share of the
// starlight and the plain average over them is therefore the fraction of the light that survives.
// Enough points to put a smooth curve under a partial eclipse, few enough that a per-body,
// per-frame loop costs nothing on the overwhelming majority of frames, which have no eclipse in
// them at all and never reach the loop.
static const int kShadowRings = 4, kShadowSpokes = 8;

// What one caster's own atmosphere lets into the middle of its shadow, as a fraction of direct
// starlight. Airless bodies return 0 and throw the hard black shadow they really do -- which is
// why a moon vanishing behind an airless world vanishes completely, while the Moon in Earth's
// shadow only reddens.
static double umbra_flux(CelestialObject *caster)
{
    cel_obj_class cls = caster->typeclass();
    if (cls != class_planet && cls != class_moon) return 0;

    double pressure = ((Planet*)caster)->get_surface_pressure();
    if (pressure <= 0) return 0;

    // Saturating in pressure for the same reason as the shader's copy of this thought: past about
    // an Earth atmosphere, more air does not put more light into the shadow, it puts less, a
    // thick enough atmosphere being simply opaque.
    return kUmbraFluxFraction * (1.0 - exp(-pressure / oneatm));
}

double eclipse_illumination(CelestialObject *cel)
{
    if (!cel || eclipse_candidates.empty()) return 1;

    cel_obj_class cls = cel->typeclass();
    if (cls != class_planet && cls != class_moon) return 1;     // a star is not lit by anything

    CelestialObject *lightcen = cel->get_light_center();
    if (!lightcen || lightcen == cel) return 1;

    ShadowCaster casters[max_eclipse_casters];
    int n = gather_shadow_casters(cel, lightcen, casters, max_eclipse_casters);
    if (!n) return 1;                                           // nearly always, and nearly free

    Point pos = cel->location.local_position;
    Point light_pos = lightcen->location.local_position;
    double light_r = lightcen->get_equatorial_radius();
    double body_r = cel->get_equatorial_radius();
    Point to_light = light_pos - pos;
    double d_light = to_light.magnitude();
    if (d_light <= 0 || light_r <= 0 || body_r <= 0) return 1;

    // The most generous shadow on offer sets the floor: if two bodies are somehow both covering
    // the star, the light refracted around the one with air still arrives.
    double floor_flux = 0;
    for (int i = 0; i < n; i++) floor_flux = fmax(floor_flux, umbra_flux(casters[i].obj));

    // Two unit vectors across the line to the star, spanning the disc the starlight falls on.
    // Any pair will do -- the samples are averaged, so where the pattern is clocked does not
    // matter -- so this just crosses the light direction with whichever axis it is least parallel
    // to, which cannot degenerate.
    Point lhat = to_light * (1.0 / d_light);
    Point ref = (fabs(lhat.x) < 0.9) ? Point(1, 0, 0) : Point(0, 1, 0);
    Point u(lhat.y*ref.z - lhat.z*ref.y, lhat.z*ref.x - lhat.x*ref.z, lhat.x*ref.y - lhat.y*ref.x);
    u.scale(1.0);
    Point v(lhat.y*u.z - lhat.z*u.y, lhat.z*u.x - lhat.x*u.z, lhat.x*u.y - lhat.y*u.x);

    double lit = 0;
    for (int ring = 0; ring < kShadowRings; ring++)
    {
        // Equal-area radii: ring k of n sits at sqrt((k+0.5)/n) of the way out, which puts the
        // same amount of cross-section behind every sample and lets them be averaged unweighted.
        double rr = body_r * sqrt((ring + 0.5) / kShadowRings);
        for (int spoke = 0; spoke < kShadowSpokes; spoke++)
        {
            // Alternate rings are clocked half a step round, so the samples do not line up into
            // spokes that a shadow edge could cross all at once.
            double th = 2 * _pi * (spoke + 0.5*(ring & 1)) / kShadowSpokes;
            Point sample = pos + u*(rr*cos(th)) + v*(rr*sin(th));
            lit += fmax(1.0 - point_obscuration(sample, light_pos, light_r, casters, n), floor_flux);
        }
    }
    lit /= (kShadowRings * kShadowSpokes);

    // Floored well below anything that can still be seen, purely so that an airless world's
    // shadow -- which lets through nothing whatsoever -- turns into a large number of magnitudes
    // rather than an infinite one.
    return fmax(lit, 1e-12);
}

void invalidate_eclipse_casters()
{
    eclipse_candidates.clear();
    eclipse_candidate_order_valid = false;
}

void refresh_eclipse_casters()
{
#if !ALIENORUM_GPU_SPHERES
    invalidate_eclipse_casters();
    return;                     // only the GPU impostor path shades eclipses
#else
    static std::vector<EclipseCandidate> scratch;
    static std::vector<EclipseCandidate> previous;
    static std::vector<size_t> slots;
    const bool indexed = performance_enabled(7);
    auto& output = indexed ? scratch : eclipse_candidates;
    output.clear();
    const auto& candidates = indexed ? frame_active_world_candidates() : frame_object_candidates();
    for (int i : candidates)
    {
        CelestialObject *c = cels[i];
        if (c->deleted) continue;

        cel_obj_class cls = c->typeclass();
        // Planets and moons only. Stars are excluded because a system's star is the light
        // source itself, not an occluder (a companion star crossing in front of the primary is
        // real but is its own rendering problem, not this one). Satellites are excluded on
        // size: an object a few meters across casts a shadow a few meters across, which is
        // below one pixel from any distance the body it orbits is still on screen.
        if (cls != class_planet && cls != class_moon) continue;
        if (!planetary_system_is_active(c)) continue;

        // Minor planets are skipped for both reasons at once -- an asteroid's shadow is never
        // resolvable, and astorb can load hundreds of thousands of them, which is exactly the
        // cost this list is meant to avoid paying per disc per frame.
        if (cls == class_planet && ((Planet*)c)->asteroid_no) continue;

        double radius = c->get_equatorial_radius();
        if (radius <= 0) continue;

        CelestialObject *lc = c->get_light_center();
        if (!lc || lc == c) continue;

        output.push_back({c, lc, radius});
    }

    if (indexed)
    {
        bool unchanged = eclipse_candidate_order_valid && previous.size() == scratch.size();
        for (size_t i = 0; unchanged && i < scratch.size(); ++i)
            unchanged = previous[i].obj == scratch[i].obj && previous[i].lightcen == scratch[i].lightcen;
        if (unchanged)
        {
            for (size_t i = 0; i < scratch.size(); ++i) eclipse_candidates[slots[i]] = scratch[i];
            return;
        }
        eclipse_candidates = scratch;
    }
    else eclipse_candidate_order_valid = false;

    // Grouped by light source, so that everything downstream can take the slice belonging to one
    // star instead of walking the whole list -- see candidates_for_light(). The order within a
    // group is the pointer order of an unstable sort and so is not meaningful, which is fine:
    // every consumer either takes the deepest shadow of the lot or ranks them itself.
    std::sort(eclipse_candidates.begin(), eclipse_candidates.end(),
        [](const EclipseCandidate &a, const EclipseCandidate &b) { return a.lightcen < b.lightcen; });
    if (indexed)
    {
        eclipse_candidate_order_valid = true;
        previous = scratch;
        slots.resize(scratch.size());
        std::unordered_map<CelestialObject*, size_t> positions;
        for (size_t i = 0; i < eclipse_candidates.size(); ++i) positions[eclipse_candidates[i].obj] = i;
        for (size_t i = 0; i < scratch.size(); ++i) slots[i] = positions[scratch[i].obj];
    }
#endif
}

// Fills in->casters/num_casters/light_angular_radius for one object about to be drawn: the
// bodies whose shadow actually reaches it, at most max_eclipse_casters of them, expressed
// relative to its own center in camera space. camera_space is the object's true (unrefracted)
// camera-space position, since a shadow is cast between two physical bodies and knows nothing
// about the light path to the observer -- see draw_sphere_gpu()'s own display_space comment.
static Point system_view_light(CelestialObject* object)
{
    CelestialObject* light = object->get_light_center();
    Point direction = light && light != object
        ? to_viewer_plane(light->location.local_position - object->location.local_position)
        : Point(0, 0, -1);
    const double length = direction.magnitude();
    return length > 0 && std::isfinite(length) ? direction * (1 / length) : Point(0, 0, -1);
}

static SystemViewCamera system_view_camera(CelestialObject* object)
{
    return SystemViewCamera(system_view_light(object), system_view_yaw, system_view_pitch);
}

static void collect_eclipse_casters(SphereImpostorInput &in, CelestialObject *cel,
    CelestialObject *lightcen, const Point &camera_space, double bounding_r)
{
    in.num_casters = 0;
    in.light_angular_radius = 0;
    if (!lightcen || lightcen == cel) return;

    Point to_light = view_mode == vm_system
        ? lightcen->location.local_position - cel->location.local_position
        : lightcen->tmprel - cel->tmprel;
    double d_light = to_light.magnitude();
    double r_light = lightcen->get_equatorial_radius();
    if (d_light <= 0 || r_light <= 0) return;

    double light_ang = asin(fmin(1.0, r_light / d_light));
    in.light_angular_radius = light_ang;
    if (eclipse_candidates.empty()) return;
    Point lhat = to_light * (1.0 / d_light);

    // Selected casters, kept sorted by `score` (see below) so that when more than
    // max_eclipse_casters qualify, the ones dropped are the ones grazing the object's edge
    // rather than the one sitting squarely on it.
    double scores[max_eclipse_casters];
    CelestialObject *chosen[max_eclipse_casters];
    int n = 0;

    // Only the bodies lit by this same star: a different system, or a different star of this one,
    // cannot be throwing this shadow. That filter is the slice, not a test in the loop.
    int lo, hi;
    candidates_for_light(lightcen, lo, hi);

    for (int c = lo; c < hi; c++)
    {
        const EclipseCandidate &cand = eclipse_candidates[c];
        if (cand.obj == cel || cand.obj == lightcen) continue;

        Point rel = view_mode == vm_system
            ? cand.obj->location.local_position - cel->location.local_position
            : cand.obj->tmprel - cel->tmprel;
        double along = rel.x*lhat.x + rel.y*lhat.y + rel.z*lhat.z;
        if (along <= 0) continue;                       // behind us with respect to the light: its shadow points away

        double dist = rel.magnitude();
        // A caster far smaller (angularly) than the star it crosses can only ever hide a sliver
        // of the disc -- 1% of it at this cutoff -- which is a dimming no one can see, and the
        // slot it would occupy is better kept for a caster that matters. This is what stops a
        // distant outer moon from crowding out the inner one actually casting the shadow.
        if (asin(fmin(1.0, cand.radius / dist)) < 0.1 * light_ang) continue;

        // Perpendicular distance from this object's center to the caster's shadow axis, against
        // how wide the shadow has spread by the time it arrives. The penumbra widens away from
        // the caster at the light's own angular radius (that spreading *is* the penumbra), and
        // bounding_r is added because the shadow only has to reach some part of the object, not
        // its center.
        Point perp = rel - lhat*along;
        double h = perp.magnitude();
        double reach = cand.radius + along*tan(light_ang) + bounding_r;
        if (h >= reach) continue;

        double score = h / reach;                       // 0 = dead centre, 1 = just grazing
        int at = n;
        while (at > 0 && scores[at-1] > score) at--;
        if (at >= max_eclipse_casters) continue;         // full, and this one is the least central
        // Shift the tail down one slot to open `at`, dropping the last entry if the list is
        // already full. n is the first free slot when it isn't.
        for (int k = (n < max_eclipse_casters) ? n : (max_eclipse_casters-1); k > at; k--)
        {
            scores[k] = scores[k-1];
            chosen[k] = chosen[k-1];
        }
        scores[at] = score;
        chosen[at] = cand.obj;
        if (n < max_eclipse_casters) n++;
    }

    for (int i = 0; i < n; i++)
    {
        // Same transform chain the object's own center goes through, so the difference below is
        // a genuine camera-space offset between the two bodies.
        Point cam = rotate3D(
            rotate3D(to_viewer_plane(chosen[i]->tmprel), center, yaxis, -(azimuth + azimuth_correction)),
            center, xaxis, altitude);
        if (view_mode == vm_system)
        {
            cam = camera_space + system_view_camera(cel).to_camera(to_viewer_plane(
                chosen[i]->location.local_position - cel->location.local_position));
        }
        in.casters[i].dx = cam.x - camera_space.x;
        in.casters[i].dy = cam.y - camera_space.y;
        in.casters[i].dz = cam.z - camera_space.z;
        in.casters[i].r = chosen[i]->get_equatorial_radius();

        // What this caster's own air lets into its shadow. An airless caster leaves this at 0
        // and casts the hard black umbra it really does -- the difference between a moon's
        // shadow crossing a planet, which stays sharp and dark, and the planet's shadow
        // swallowing that moon, which glows.
        in.casters[i].umbra_tint[0] = in.casters[i].umbra_tint[1] = in.casters[i].umbra_tint[2] = 0;
        in.casters[i].umbra_light = 0;
        cel_obj_class ccls = chosen[i]->typeclass();
        if (ccls == class_planet || ccls == class_moon)
        {
            Planet *cpl = (Planet*)chosen[i];
            double pressure = cpl->get_surface_pressure();
            if (pressure > 0)
            {
                double high[3], low[3], umbra[3];
                atmosphere_colors(cpl, high, low, umbra);
                // Saturating in pressure, not proportional: past about an Earth atmosphere, more
                // air makes the light redder (which the colors above already say) but not
                // brighter -- past a point it makes it dimmer, since a thick enough atmosphere
                // is simply opaque. Venus casts a darker shadow than Earth, not a brighter one.
                double thickness = 1.0 - exp(-pressure / oneatm);
                for (int k = 0; k < 3; k++) in.casters[i].umbra_tint[k] = umbra[k];
                in.casters[i].umbra_light = kUmbraLight * thickness;
            }
        }
    }
    in.num_casters = n;
}

// ---- Atmospheric color -----------------------------------------------------------------
//
// What a world's air looks like, both from outside it (the lit band on its limb) and from
// inside its own shadow (the copper light an eclipse falls into). Both come from one place: the
// Rayleigh/particulate mix draw_sky_gradient() already paints that world's sky with when you
// stand on it, so a planet whose skies are butterscotch has a butterscotch limb and throws a
// butterscotch shadow, with nothing tuned twice to say so.
//
// The two directions differ only in path length. Looking *at* the air high on the limb, light
// has been scattered towards us over a short path, and we see the scattered color directly --
// blue on Earth, for exactly the reason the sky is. Looking *through* it, along a path grazing
// the whole limb, the same scattering has removed that blue on the way, and what survives is
// the complement: the transmission exp(-depth * scattering), which is why sunsets are red and
// why the shadow behind a world is red rather than black. So both colors below come from one
// pair of numbers -- how strongly this air scatters, and how much of it the light crossed.
//
// out_high  = scattered color, for the top of the limb band.
// out_low   = transmitted color at grazing incidence, for the bottom of it (sunset colors).
// out_umbra = transmitted color over a path twice as long again -- light that had to graze the
//             limb and bend inwards to reach the shadow at all.
// Each is normalized to a brightest channel of 1 and then scaled by how much air there is, so
// a thin atmosphere is not merely paler but dimmer.
static bool visible_opaque_cloud_deck(Planet* planet)
{
    return show_clouds && planet->cloud_map && planet->cloud_map->is_complete()
        && !planet->clouds_are_transparent();
}

static double visible_atmospheric_pressure(Planet* planet)
{
    const double pressure = planet->get_surface_pressure();
    // An opaque deck hides the lower column. Its altitude is not constrained, so
    // use a 0.1-atmosphere cloud-top scenario rather than the surface pressure.
    return uses_rocky_map(planet->type) && visible_opaque_cloud_deck(planet)
        ? fmin(pressure, .1 * oneatm) : pressure;
}

static Color atmospheric_material_color(Planet* planet)
{
    // Generated map colors are reflectance; the source spectrum is applied by the lighting path.
    Color color = !planet->is_bv_observed && std::isfinite(planet->generated_texture_bv)
        && planet->generated_texture_bv == planet->BV_color
        ? planet->generated_texture_color : Color::color_from_planet(0, planet, planet_bv_correction, false);
    color.normalize(1);
    return color;
}

static void atmosphere_colors(Planet *pl, double out_high[3], double out_low[3], double out_umbra[3], bool external_view)
{
    for (int i = 0; i < 3; i++) out_high[i] = out_low[i] = out_umbra[i] = 0;

    double pressure = external_view ? visible_atmospheric_pressure(pl) : observer_pressure(pl);
    if (pressure <= 0) return;

    // For gas giants and ice giants, most of that atmosphere is below the
    // opaque part, below the cloud tops.
    if (uses_gaseous_map(pl->type))
        pressure = fmin(5*oneatm, pressure/100);

    // Matches draw_sky_gradient() exactly: Rayleigh scattering in the fixed 0.37/0.58/0.81 blue-
    // weighted ratio, crossfaded against the world's own color where particulates (dust, haze,
    // smog) scatter greyly instead and hand the sky the ground's color back.
    double particulates = pl->get_particulates();
    double Rayleigh = 1.0 - particulates;
    const Color pcol = atmospheric_material_color(pl);

    const double scatter[3] = {0.37, 0.58, 0.81};
    double haze[3] = {pcol.red, pcol.green, pcol.blue};
    double high[3], low[3], umbra[3];

    // How much air a grazing ray crosses, in units where 1 is roughly Earth's. Compressed hard
    // (a fourth root) because pressure ranges over orders of magnitude between the worlds this
    // app carries -- Mars at 0.006 atm and Venus at 92 -- while the color it produces does not.
    double depth = kAtmosphereOpticalDepth * fmin(3.0, fmax(0.2, pow(pressure / oneatm, 0.25)));

    for (int i = 0; i < 3; i++)
    {
        high[i] = Rayleigh*scatter[i] + particulates*haze[i];
        low[i] = exp(-depth * scatter[i]);
        umbra[i] = exp(-2.0 * depth * scatter[i]);
    }

    // Particulates redden a long path too, but they do it greyly -- they scatter all colors
    // much alike -- so they get folded into the transmitted colors as the world's own hue
    // rather than through the wavelength-dependent exponential above.
    for (int i = 0; i < 3; i++)
    {
        low[i] = Rayleigh*low[i] + particulates*haze[i]*low[i];
        umbra[i] = Rayleigh*umbra[i] + particulates*haze[i]*umbra[i];
    }

    // Amount of air, as an overall brightness: 1 for an Earth-like atmosphere and up, falling
    // away for a thin one so Mars's limb is a faint line where Earth's is a bright thread.
    double amount = fmin(1.0, pow(pressure / oneatm, 0.25));

    double *outs[3] = {out_high, out_low, out_umbra};
    double *ins[3] = {high, low, umbra};
    for (int k = 0; k < 3; k++)
    {
        double mx = fmax(ins[k][0], fmax(ins[k][1], ins[k][2]));
        if (mx <= 0) continue;
        for (int i = 0; i < 3; i++) outs[k][i] = (ins[k][i] / mx) * amount;
    }
}

// Shared density and composition model, independent of observer illumination.
static PressureHaze planetary_pressure_scattering(Planet* planet, bool enabled = PRESSURE_HAZE,
    double* column_height_m = nullptr)
{
    return planet ? planet->pressure_scattering(enabled, column_height_m) : PressureHaze{};
}

// Shared airlight and extinction for the sky, terrain, and scenery.
static PressureHaze surface_pressure_haze(Planet* planet)
{
    #if !PRESSURE_HAZE
    return {};
    #else
    if (!show_clouds || !planet) return {};
    double column_height = 0;
    const auto local = planet->observer_atmosphere(viewer_eye_height);
    PressureHaze haze = planet->pressure_scattering(true, &column_height, &local);
    if (!haze.active()) return haze;
    double high[3], low[3], umbra[3];
    atmosphere_colors(planet, high, low, umbra);
    const Color star = Color::reflected_daylight(planet->get_light_center());
    const double illumination = std::clamp(atmospheric_daylight()
        + .01 * std::max(0.0, starlight), 0.0, 1.0);
    const double tint[] = {star.red, star.green, star.blue};
    std::array<double, 3> airlight;
    for (int channel = 0; channel < 3; ++channel) airlight[channel] = .35 + .65 * low[channel];
    if (planet->overcast)
    {
        // An opaque deck supplies diffuse illumination, not a grazing sunset beam.
        // Use the same palette as cloud lighting so Venus retains its yellow sky.
        airlight = {1, 1, 1};
        if (planet->cloud_map && planet->cloud_map->is_complete())
        {
            const RGB3 deck = planet->cloud_map->color_at(viewer_lat, viewer_lon);
            const double maximum = std::max({double(deck.r), double(deck.g), double(deck.b)});
            airlight = maximum > 0 ? std::array<double, 3>{deck.r / maximum, deck.g / maximum, deck.b / maximum}
                : std::array<double, 3>{0, 0, 0};
        }
    }
    // A diffuse illumination closure, not a full radiative-transfer solution.
    for (int channel = 0; channel < 3; ++channel) airlight[channel] *= tint[channel];
    haze.illuminate(airlight, illumination, column_height);
    return haze;
    #endif
}

static ImU32 pressure_haze_blend(ImU32 color, const std::array<double, 3>& transmission, ImU32 airlight)
{
    const int shifts[] = {IM_COL32_R_SHIFT, IM_COL32_G_SHIFT, IM_COL32_B_SHIFT};
    ImU32 result = color & IM_COL32_A_MASK;
    for (int channel = 0; channel < 3; ++channel)
    {
        const double value = ((color >> shifts[channel]) & 255) * transmission[channel]
            + ((airlight >> shifts[channel]) & 255) * (1 - transmission[channel]);
        result |= static_cast<ImU32>(std::clamp(value, 0.0, 255.0)) << shifts[channel];
    }
    return result;
}

static ImU32 pressure_haze_color(const PressureHaze& haze, ImU32 color, double distance)
{
    if (!haze.active()) return color;
    const ImU32 airlight = IM_COL32(haze.light[0], haze.light[1], haze.light[2], 255);
    const std::array<double, 3> transmission =
    {
        haze.transmission(distance, 0), haze.transmission(distance, 1), haze.transmission(distance, 2)
    };
    return pressure_haze_blend(color, transmission, airlight);
}

static void draw_pressure_haze_sky(Planet* planet, const PressureHaze& haze)
{
    if (!haze.active() || dragging || whtbkgd) return;
    static int frame = -1;
    static Planet* world = nullptr;
    if (frame == ImGui::GetFrameCount() && world == planet) return;
    frame = ImGui::GetFrameCount();
    world = planet;
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2(dispcx * 2, dispcy * 2),
        IM_COL32(haze.light[0], haze.light[1], haze.light[2], haze.sky_opacity * 255));
}

// The ring plane's normal in camera space -- the planet's local +Y (polar) axis, rotated
// forward into camera space by the *same* forward chain a position goes through (tilt, then
// to_viewer_plane, then camera azimuth/altitude), applied to a direction instead of a position
// (so the translation step, "+= cel->tmprel", is correctly skipped -- directions aren't
// translated). No spin term: the CPU ring code never rotates ring geometry by timeofday() at
// all, rings not spinning with the planet.
//
// Do NOT reach for draw_sphere_gpu()'s "undo_to_local" helper here, with or without its spin
// step. That helper computes something genuinely different: applying the *inverse*-ordered
// chain to a standard basis vector e_i returns R^-1*e_i, i.e. row i of the forward rotation
// matrix R -- correct for its actual purpose (the sphere fragment shader reconstructs R^-1*n as
// n.x*basisX + n.y*basisY + n.z*basisZ, which only works out because each basis vector is a
// *row* of R used as a *column* of that reconstruction -- a transpose identity, not a literal
// "axis expressed in camera space"). What a ring plane requires is a genuine forward transform,
// R*(0,1,0) -- a different vector from R^-1*(0,1,0) whenever R isn't symmetric, which is
// generally the case.
//
// Shared by the ring and sphere renderers so the ring and its shadow use the same plane.
static Point ring_plane_normal(CelestialObject *cel)
{
    if (view_mode == vm_system)
    {
        return system_view_camera(cel).to_camera(to_viewer_plane(rotate3D(Point(0, 1, 0), center,
            cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a)));
    }
    return rotate3D(
        rotate3D(
            to_viewer_plane(rotate3D(Point(0, 1, 0), center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a)),
            center, yaxis, -(azimuth + azimuth_correction)),
        center, xaxis, altitude);
}

static std::pair<double, double> observer_surface_radii(CelestialObject* body, const Point& axes, double distance)
{
    if (distance <= 0 || axes.x <= 0 || axes.y <= 0 || axes.z <= 0)
        return {body->volumetric_mean_radius, body->volumetric_mean_radius};
    Point local = rotate3D(center - body->tmprel, center, body->location.equatorial_plane.v, body->location.equatorial_plane.a);
    local = rotate3D(local, center, yaxis, body->timeofday());
    const Point unit(local.x / axes.x, local.y / axes.y, local.z / axes.z);
    const double radial = distance / unit.magnitude();
    if (!body->surf_map || uses_gaseous_map(body->type)) return {radial, radial};
    const double latitude = atan2(unit.y, hypot(unit.x, unit.z));
    const double longitude = atan2(-unit.x, unit.z);
    return {radial, radial + static_cast<Planet*>(body)->exposed_elevation(latitude, longitude)};
}

static Point viewer_direction_to_body(CelestialObject* cel, Point direction)
{
    direction = to_viewer_plane(direction, -1);
    direction = rotate3D(direction, center, cel->location.equatorial_plane.v, cel->location.equatorial_plane.a);
    return rotate3D(direction, center, yaxis, cel->timeofday());
}

static Point camera_direction_to_body(CelestialObject* cel, Point direction)
{
    if (view_mode == vm_system)
    {
        direction = system_view_camera(cel).from_camera(direction);
    }
    else
    {
        direction = rotate3D(direction, center, xaxis, -altitude);
        direction = rotate3D(direction, center, yaxis, azimuth + azimuth_correction);
    }
    return viewer_direction_to_body(cel, direction);
}

static bool disc_uses_refraction()
{
    return view_mode == vm_horizon && whereami > 0 && cels && cels[whereami]
        && uses_rocky_map(cels[whereami]->type) && static_cast<Planet*>(cels[whereami])->get_surface_pressure();
}

static double visible_ring_radius(const Planet& planet, double equatorial_radius)
{
    if (view_mode != vm_system) return planet.ring_radius;
    const double limit = 3 * equatorial_radius;
    // Before opacity textures arrive, the fallback would fill an entirely hidden ring.
    if (planet.ring_inner_radius >= limit) return 0;
    return std::min(planet.ring_radius, limit);
}

int draw_sphere_gpu(CelestialObject* cel, double arad)
{
    if (exclude_observing_object(cel)) return 0;
    const Point cel_azrot = rotate3D(to_viewer_plane(cel->tmprel), center, yaxis, -(azimuth + azimuth_correction));
    Point camera_space = rotate3D(cel_azrot, center, xaxis, altitude);
    Point display_space = disc_uses_refraction() ? rotate3D(refract_true_point(cel_azrot), center, xaxis, altitude) : camera_space;
    const double R = cel->get_equatorial_radius();
    if (view_mode == vm_system) camera_space = display_space = Point(0, 0, R * 10);

    const cel_obj_class cls = cel->typeclass();
    Point axes = object_surface_axes(cel);
    if (whereami < 0 && view_mode == vm_spaceship && (cls == class_planet || cls == class_moon)
        && cel->surf_map && !uses_gaseous_map(cel->type))
    {
        const double distance = cel->tmprel.magnitude();
        if (distance < std::max({axes.x, axes.y, axes.z}))
        {
            // A camera over a valley can sit inside the reference ellipsoid.
            const auto [datum, terrain] = observer_surface_radii(cel, axes, distance);
            if (terrain > 0 && terrain < distance && distance < datum) axes *= terrain / datum;
        }
    }
    const double bounding_r = std::max({axes.x, axes.y, axes.z});
    spawn_texture_load(cel);

    const Point basisX = camera_direction_to_body(cel, Point(1, 0, 0));
    const Point basisY = camera_direction_to_body(cel, Point(0, 1, 0));

    Color col = cls == class_star
        ? Color::color_from_star(4.2, (Star*)cel, cel->BV_color)
        : Color::color_from_planet(4.2, cel);
    RGB3 rgb = Color::rgb_from_color(col, -1);
    ImU32 solid_color = IM_COL32(rgb.r, rgb.g, rgb.b, 255);

    // Gas giants (Jupiter etc.) get their texture into cloud_map, never surf_map -- rocky
    // bodies (Earth, Moon, Io) use surf_map. Matches the CPU path's own priority.
    Map *day_map = cel->get_day_map();

    Map* bump_map = cel->surf_map ? cel->surf_map : day_map;
    const bool bump_eligible = (cls == class_planet || cls == class_moon)
        && bump_map && bump_map->has_bump_data();

    // Lighting: matches the CPU path's own Lambertian day/night blend (see the "self_luminous"/
    // "daylight" logic further down in this file, in the CPU polygon-shading loop).
    CelestialObject *lightcen = cel->get_light_center();
    if (!lightcen)
    {
        lightcen = cel;
    }
    bool self_luminous = (lightcen == cel);

    double limb_a = 0, limb_b = 0;
    if (self_luminous)
    {
        if (cel->typeclass() == class_star) ((Star*)cel)->limb_darkening_coefficients(limb_a, limb_b);
        else { limb_a = 0.49; limb_b = 0.21; }          // repli de type solaire
    }

    Point light_dir(0, 0, 1);
    if (!self_luminous)
    {
        if (view_mode == vm_system)
        {
            light_dir = system_view_camera(cel).to_camera(system_view_light(cel));
        }
        else
        {
            Point light_camera_space = rotate3D(
                rotate3D(to_viewer_plane(lightcen->tmprel), center, yaxis, -(azimuth + azimuth_correction)),
                center, xaxis, altitude);
            light_dir = light_camera_space - camera_space;
            double mag = light_dir.magnitude();
            if (mag > 0) light_dir = light_dir * (1.0 / mag);
        }
    }

    double atm_pressure = (whereami >= 0 && cels && cels[whereami] && uses_rocky_map(cels[whereami]->type)) ? observer_pressure(static_cast<Planet*>(cels[whereami])) : 0;
    double atm_yellowing = 0;
    if (atm_pressure && view_mode == vm_horizon)
    {
        double zenith_rad = find_3D_angle(cel->viewrel, yaxis, center);
        atm_yellowing = Color::compute_atmospheric_yellowing(atm_pressure, zenith_rad) * 3;
    }

    Color daylight = Color::reflected_daylight(lightcen, atm_yellowing);

    SphereImpostorInput in;
    in.cx = display_space.x; in.cy = display_space.y; in.cz = display_space.z; in.r = bounding_r;
    in.axis_x = axes.x; in.axis_y = axes.y; in.axis_z = axes.z;
    in.basisX[0] = basisX.x; in.basisX[1] = basisX.y; in.basisX[2] = basisX.z;
    in.basisY[0] = basisY.x; in.basisY[1] = basisY.y; in.basisY[2] = basisY.z;
    in.day_map_texture = gputex_for(day_map);
    Map *night_map = cel->get_night_map();
    in.night_map_texture = gputex_for(night_map);
    in.bump_map_texture = bump_eligible ? gputex_bump_for(bump_map) : 0;
    in.bump_strength = in.bump_map_texture && bounding_r > 0 ? 1.0 / bounding_r : 0.0;
    in.fallback_color = solid_color;
    in.light_dir[0] = light_dir.x; in.light_dir[1] = light_dir.y; in.light_dir[2] = light_dir.z;
    in.daylight_tint[0] = daylight.red; in.daylight_tint[1] = daylight.green; in.daylight_tint[2] = daylight.blue;
    in.self_luminous = self_luminous;
    in.limb_a = limb_a;
    in.limb_b = limb_b;
    if (self_luminous && cls == class_star)
    {
        wd_limb_profile((Star*)cel, in.wd_limb);
        Color filter = Color::color_from_magnitude_indices(0, -bv_correction + atm_yellowing);
        filter.normalize(1);
        in.daylight_tint[0] = pow(filter.red, 1.0 / 3);
        in.daylight_tint[1] = pow(filter.green, 1.0 / 3);
        in.daylight_tint[2] = pow(filter.blue, 1.0 / 3);
        if (day_map && day_map->procedurally_generated)
        {
            const Color tint = Color::stellar_texture_tint((Star*)cel);
            in.daylight_tint[0] *= tint.red;
            in.daylight_tint[1] *= tint.green;
            in.daylight_tint[2] *= tint.blue;
        }
    }
    in.night_illum = night_map ? 0.0 : starlight;
    in.redlight_mode = false;
    // The band of lit air on this world's own limb. Its height is the world's own pressure
    // scale height (so a hydrogen giant's is puffy and Mars's is thin), and its colors come from
    // the same place its skies do -- see atmosphere_colors() above.
    in.atmosphere_height = 0;
    for (int k = 0; k < 3; k++)
    {
        in.atmosphere_color[k] = in.atmosphere_low_color[k] = 0;
    }
    if (!self_luminous && (cls == class_planet || cls == class_moon))
    {
        Planet *pl = (Planet*)cel;
        double scale_height = pl->estimate_scale_height();
        if (scale_height > 0)
        {
            in.atmosphere_height = kAtmosphereScaleHeights * scale_height;
            double umbra_unused[3];
            atmosphere_colors(pl, in.atmosphere_color, in.atmosphere_low_color, umbra_unused, true);
            #if DISC_SCATTERING
            if (show_clouds && uses_rocky_map(pl->type))
            {
                double column_height = 0;
                const auto scattering = planetary_pressure_scattering(pl, true, &column_height);
                const double surface_pressure = pl->get_surface_pressure();
                const double visible_fraction = surface_pressure > 0
                    ? visible_atmospheric_pressure(pl) / surface_pressure : 0;
                for (int channel = 0; channel < 3; ++channel)
                    in.atmosphere_optical_depth[channel] = scattering.extinction[channel] * column_height * visible_fraction;
            }
            #endif
        }
    }

    if (self_luminous)
    {
        in.num_casters = 0;
        in.light_angular_radius = 0;
    }
    else
    {
        collect_eclipse_casters(in, cel, lightcen, camera_space, bounding_r + in.atmosphere_height);
    }

    // A ringed planet shadowed by its own rings -- Saturn's dark band across the winter
    // hemisphere. Deliberately not gated on use_gpu_ring (see its comment in draw_sphere()):
    // that flag says whether the *rings* are drawn analytically this frame, while the shadow
    // they throw is a property of the planet's own surface and belongs with the disc either
    // way. Handed the same plane normal and the same opacity map the ring impostor draws with.
    in.ring_normal[0] = in.ring_normal[1] = in.ring_normal[2] = 0;
    in.ring_inner_r = in.ring_outer_r = 0;
    in.ringx_map_texture = 0;
    if (!self_luminous && cls == class_planet && ((Planet*)cel)->ring_radius > R)
    {
        Point ring_normal = ring_plane_normal(cel);
        in.ring_normal[0] = ring_normal.x;
        in.ring_normal[1] = ring_normal.y;
        in.ring_normal[2] = ring_normal.z;
        in.ring_inner_r = R;
        in.ring_outer_r = ((Planet*)cel)->ring_radius;
        in.ringx_map_texture = gputex_for(cel->ringx_map);
        in.radial_ring_shadow = cel->ringx_map && cel->ringx_map->procedurally_generated;
    }

    // The GPU samples the same projected sky rows as CPU objects and the background.
    // These reference fields remain available for standalone impostor callers.
    in.apply_sky_blend = false;
    if (!self_luminous && view_mode == vm_horizon && !sky_grad.empty())
    {
        auto it = sky_grad.rbegin();
        in.sky_horizon_y = (double)it->first;
        in.sky_color[0] = it->second.r / 255.0;
        in.sky_color[1] = it->second.g / 255.0;
        in.sky_color[2] = it->second.b / 255.0;
        in.apply_sky_blend = true;
    }

    double xmin=1e29, ymin=1e29, xmax=0, ymax=0;
    bool ok = queue_sphere_impostor(in,
        (view_mode == vm_system) ? (arad*10.0/dispcx) : zoom,
        (view_mode == vm_system) ? cel->drawnx : dispcx,
        (view_mode == vm_system) ? cel->drawny : dispcy,
        dispcx,
        &xmin, &ymin, &xmax, &ymax);
    if (!ok) return 0;

    cel->drawnxmin = xmin;
    cel->drawnxmax = xmax;
    cel->drawnymin = ymin;
    cel->drawnymax = ymax;
    // Screen bounds are for clipping and picking, never a substitute for the projected center.

    ImGuiIO& io = ImGui::GetIO();
    /*std::cout << cel->name << ": " << xmin << "," << ymin << " ~ " << xmax << "," << ymax
        << " disp=" << io.DisplaySize.x << "," << io.DisplaySize.y
        << std::endl;*/
    if (xmax > 0 && xmin < io.DisplaySize.x && ymax > 0 && ymin < io.DisplaySize.y)
    {
        cel->onscreen = true;
    }
    else
    {
        cel->onscreen = false;
    }

    return cel->onscreen ? (fmax(xmax - xmin, ymax - ymin) / 2) : 0;
}

void draw_ring_gpu(CelestialObject* cel, double arad)
{
    Planet *pl = (Planet*)cel;
    Point cel_azrot = rotate3D(to_viewer_plane(cel->tmprel), center, yaxis, -(azimuth + azimuth_correction));
    Point camera_space = rotate3D(cel_azrot, center, xaxis, altitude);
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    bool standing_on_it = (whereami >= 0 && cel->seqno == whereami);
    Point display_space = (view_mode == vm_horizon && !standing_on_it)
        ? rotate3D(airy_rock ? refract_true_point(cel_azrot) : cel_azrot, center, xaxis, altitude)
        : camera_space;
    double R = cel->get_equatorial_radius();

    if (view_mode == vm_system)
    {
        camera_space = display_space = Point(0, 0, R * 10);
        if (arad <= 0.0 && cel->drawnxmax > cel->drawnxmin)
        {
            arad = (cel->drawnxmax - cel->drawnxmin) * 0.5;
        }
    }

    Point normal = ring_plane_normal(cel);

    CelestialObject *lightcen = cel->get_light_center();
    bool self_luminous = (lightcen == cel);
    Point light_dir(0, 0, 1);
    if (!self_luminous)
    {
        if (view_mode == vm_system)
        {
            light_dir = system_view_camera(cel).to_camera(system_view_light(cel));
        }
        else
        {
            Point light_camera_space = rotate3D(
                rotate3D(to_viewer_plane(lightcen->tmprel), center, yaxis, -(azimuth + azimuth_correction)),
                center, xaxis, altitude);
            light_dir = light_camera_space - camera_space;
            double mag = light_dir.magnitude();
            if (mag > 0)
            {
                light_dir = light_dir * (1.0 / mag);
            }
        }
    }

    RingImpostorInput in;
    in.cx = display_space.x; in.cy = display_space.y; in.cz = display_space.z;
    in.inner_r = R; in.outer_r = pl->ring_radius;
    in.visible_outer_r = visible_ring_radius(*pl, R);
    if (in.visible_outer_r <= R) return;
    in.normal[0] = normal.x; in.normal[1] = normal.y; in.normal[2] = normal.z;
    in.oblateness = cel->oblateness;
    in.ring_map_texture = gputex_for(cel->ring_map);
    in.ringx_map_texture = gputex_for(cel->ringx_map);
    in.radial_color = cel->ring_map && cel->ring_map->procedurally_generated;
    in.radial_opacity = cel->ringx_map && cel->ringx_map->procedurally_generated;
    in.fallback_color = IM_COL32(225, 208, 192, 255);   // matches the CPU path's default rgb
    const Color ring_light = Color::reflected_daylight(lightcen);
    in.incident_tint[0] = ring_light.red;
    in.incident_tint[1] = ring_light.green;
    in.incident_tint[2] = ring_light.blue;
    in.light_dir[0] = light_dir.x; in.light_dir[1] = light_dir.y; in.light_dir[2] = light_dir.z;
    in.self_luminous = self_luminous;
    in.amt_lit = (view_mode == vm_system) ? std::clamp((1 - light_dir.z) * .5, 0.0, 1.0) : pl->amt_lit;
    in.redlight_mode = false;

    queue_ring_impostor(in,
        (view_mode == vm_system) ? (arad * 10.0 / dispcx) : zoom,
        (view_mode == vm_system) ? cel->drawnx : dispcx,
        (view_mode == vm_system) ? cel->drawny : dispcy,
        dispcx);
}

// ---- Releasing the universe --------------------------------------------------------------
//
// Flying into a star unlinks every object but the Sun from `cels` (see draw_sphere() below) and
// leaves the app in its "no universe" state. That unlinking used to be the whole of it, which
// orphaned the objects rather than freeing them: half a million CelestialObjects, their Orbits,
// their Locale arrays, and their Maps -- and the Maps are the part that matters, since a single
// 10000x5000 surface map is 150 MB of channel data against a few hundred bytes for the object
// that owns it.
//
// It cannot simply delete them on the spot, for two reasons, and the pair of functions below is
// what each of them costs:
//
//   * Other things hold raw pointers into those objects -- hdcache, hipcache, the
//     constellation and first-letter indices, the constellation line endpoints, the astorb and
//     comet catalog rows, mycenobj. A dangling entry there is strictly worse than the leak being
//     fixed: find_object() would go on handing back seqno values whose cels[] slot is now null,
//     and whereami/selected get set straight from those. So the forgetting is not separable from
//     the freeing, and release_universe_objects() does both halves at once.
//
//   * A detached load_textures() thread writes into the object it was handed -- its maps, its
//     has_real_maps flag -- for as long as it runs, and generating a procedural map can run for
//     minutes (hence the "this may take a few minutes" notice in the map editor). Freeing an
//     object while one of those is in flight turns a leak into a use-after-free. So the objects
//     are handed to reap_released_objects(), which the main loop calls once a frame and which
//     does nothing until texture_loads_pending has come back down. Waiting by returning rather
//     than by sleeping is what keeps the render thread out of it.
static std::vector<CelestialObject*> released_objects;

void release_universe_objects()
{
    Serialization::finish_file_saves();
    // Collected before the caller unlinks them -- afterwards there is no way left to find them.
    for (int i = 1; cels[i] && i < MAX_CELOBJS; i++)
        if (cels[i] != cels[0]) released_objects.push_back(cels[i]);

    if (hdcache)  memset(hdcache,  0, sizeof(Star*) * (MAX_HD+1));
    if (hipcache) memset(hipcache, 0, sizeof(Star*) * (MAX_HIP+1));
    constellation_index.clear();
    first_letter_index.clear();
    for (Constellation &c : constellations)
        for (ConsLine &ln : c.lines) ln.a = ln.b = nullptr;
    for (AstorbRow &row : astorb) row.cel = nullptr;
    for (CometRow &row : comets) row.cel = nullptr;

    // Rebuilt from scratch by refresh_eclipse_casters() at the top of every
    // compute_object_draw_coordinates(), but it is holding pointers right now -- this runs
    // mid-frame, from inside draw_objects().
    invalidate_eclipse_casters();

    last_xplored_cen = last_neighb_cen = nullptr;

    // compute_object_draw_coordinates() only reassigns mycenobj when whereami >= 0, and the
    // caller has just set whereami to -1, so this would otherwise keep pointing at a released
    // object -- and it is dereferenced unguarded on the next frame.
    mycenobj = cels[0];
}

void reap_released_objects()
{
    if (released_objects.empty()) return;
    if (texture_loads_pending > 0) return;      // try again next frame

    // Keyed on Map*, and every Map below is about to stop existing. Left alone, a later Map
    // allocated at the same address would collide with the stale entry and draw its texture.
    gputex_clear_cache();

    // StarMulti objects are shared between the members of a multiple system, so unlink() -- which
    // nulls the pointer in every member -- is what stops the second member of a pair from
    // deleting one the first already did. Same order, and the same reasoning, as main()'s own
    // teardown on the way out.
    for (CelestialObject *c : released_objects)
    {
        if (c->typeclass() == class_star && ((Star*)c)->multisys)
        {
            StarMulti *sm = ((Star*)c)->multisys;
            sm->unlink();
            delete sm;
        }
    }

    for (CelestialObject *c : released_objects)
    {
        // Nulled after deleting rather than left to the destructors: ~Star, ~Planet and ~Comet
        // each free the orbit, but ~Galaxy and ~Satellite do not exist and ~CelestialObject is
        // defaulted, so doing it here is the only way to cover all five without knowing which is
        // which. The destructors that do free it then see nullptr and leave it alone.
        delete c->orbit;
        c->orbit = nullptr;

        // Nothing frees the maps or the locales at all -- not any destructor, not main(). The
        // aliasing pass is defensive: nothing currently points two of these at one Map, and a
        // double delete would be a far worse regression than the leak being fixed here.
        Map *maps[5] = { c->surf_map, c->cloud_map, c->night_map, c->ring_map, c->ringx_map };
        for (int m = 0; m < 5; m++)
        {
            if (!maps[m]) continue;
            for (int n = m+1; n < 5; n++) if (maps[n] == maps[m]) maps[n] = nullptr;
            delete maps[m];
        }
        c->surf_map = c->cloud_map = c->night_map = c->ring_map = c->ringx_map = nullptr;

        delete[] c->locales;
        c->locales = nullptr;
        c->nlocales = 0;

        delete c;
    }

    released_objects.clear();
    released_objects.shrink_to_fit();
    std::cout << "Released destroyed universe." << std::endl;
}

int draw_sphere(CelestialObject* cel, double arad)
{
    if (exclude_observing_object(cel)) return 0;
    if (cel->typeclass() == class_planet) static_cast<Planet*>(cel)->ensure_environment();
    if (view_mode == vm_system) cel->tmprel = Point(AU, 0, 0);
    double d = cel->tmprel.magnitude(), horizon_angle, elevation = 0;
    cel_obj_class cls = cel->typeclass();
    if ((cls == class_planet || cls == class_moon) && arad * dispcx >= 16)
    {
        Point local = view_mode == vm_system
            ? to_viewer_plane(system_view_camera(cel).from_camera(Point(0, 0, -1)), -1)
            : to_viewer_plane(center - cel->tmprel, -1);
        local = rotate3D(local, center, cel->location.equatorial_plane.v, cel->location.equatorial_plane.a);
        local = rotate3D(local, center, yaxis, cel->timeofday());
        static_cast<Planet*>(cel)->update_surface_phase(atan2(local.y, hypot(local.x, local.z)), atan2(-local.x, local.z));
    }
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    if (d > light_year*zoom) return 0;

    double bs = 0;
    if (cls == class_planet || cls == class_moon)
    {
        bs = (((Planet*)cel)->surf_map && ((Planet*)cel)->surf_map->has_bump_data())
            ? ((Planet*)cel)->estimate_bump_scale() : 0;
    }

    ImGuiIO& io = ImGui::GetIO();

    const bool planetary = cls == class_planet || cls == class_moon;
    const bool inside_surface = planetary && (d < cel->volumetric_mean_radius || took_off_from == cel->seqno)
        ? d < observer_surface_radii(cel, object_surface_axes(cel), d).second : d < cel->volumetric_mean_radius;
    // The camera-to-body vector points along incoming motion. A launch can
    // briefly overlap the rendered surface while already moving away from it.
    const bool leaving = took_off_from == cel->seqno
        && (spaceship_launch_protected(cel)
            || cel->tmprel.x * velocity.x + cel->tmprel.y * velocity.y + cel->tmprel.z * velocity.z <= 0);
    if (planetary && inside_surface && whereami < 0 && view_mode == vm_spaceship && !leaving)
    {
        land_inside_world(*static_cast<Planet*>(cel));
        return 0;
    }
    if ((cls == class_star && inside_surface) || (cls == class_satellite && d < 100))
    {
        if (velocity.magnitude() && took_off_from != cel->seqno)
        {
            double d1 = (cel->tmprel + velocity).magnitude();
            if (d1 > d)
            {
                if (cls == class_star)
                {
                    // Arriving inside a star must not erase the saved universe.
                    whereami = cel->seqno;
                    selected = trackidx = -1;
                    mycenobj = cel->cenobj ? cel->cenobj : cel;
                    viewer_locale.clear();
                    velocity = center;
                    here = cel->location;
                    set_viewer_location_and_plane();
                    viewchanged = true;
                    return 0;
                }
                else if (cls == class_satellite)
                {
                    whereami = cel->seqno;
                    viewer_locale = "";
                    velocity = Point(0,0,0);
                    return 0;
                }
            }
        }
    }
    cel->drawnxmin = cel->drawnxmax = cel->drawnx;
    cel->drawnymin = cel->drawnymax = cel->drawny;
    if (sphresolution < 0.001/sphere_quality) sphresolution = 0.001/sphere_quality;
    bool wireframe = (view_mode != vm_system) && inside_surface && !leaving;
    if (whereami<0 || cels[whereami]->type != artificial) cel->onscreen = false;

    bool use_gpu_disc = false, use_gpu_ring = false;
#if ALIENORUM_GPU_SPHERES
    // vm_skymap isn't a pinhole camera (see Cartesian2D in point.cpp), so the camera-space
    // math draw_sphere_gpu() relies on doesn't apply there; fall through to the CPU path.
    use_gpu_disc = (view_mode == vm_system) || (!wireframe && view_mode != vm_skymap);

    // Deliberately its own condition, not just "use_gpu_disc" -- independent of
    // cel->onscreen and the close-range "d < volumetric_mean_radius" check baked into
    // `wireframe`. Both of those describe the *disc's* own state (is the disc's own small
    // bounding box on screen; is the camera essentially at the planet's surface), neither of
    // which says anything about whether the ring -- routinely 2-2.5x larger than the planet
    // itself -- is visible. Coupling ring rendering to the disc's wireframe/onscreen state
    // produced a feedback flicker: with the planet off-screen but the ring still (correctly)
    // extending into view, onscreen reads false -> GPU ring path off -> the CPU wireframe
    // ring-line code runs instead, whose own onscreen check is far more generous (any ring
    // vertex landing in the visible screen region, not just the disc's own bbox) -> flips
    // onscreen back true next frame -> GPU path back on -> the disc's own onscreen check (now
    // looking at the disc's narrow bbox again) fails again -> flips back off -> repeat. The
    // ring has its own independent visibility test in queue_ring_impostor(); it doesn't have
    // to borrow the disc's.
    use_gpu_ring = (/* !dragging && */ view_mode != vm_skymap);
#endif
    // Gap filling tracks adjacent vertices within the preceding latitude row.
    int i, j, l, m, lastm = 0, n, result=0;
    Cartesian2D prev, zdes;
    std::vector<ImVec2> todraw;
    std::vector<Point> tdland;
    std::vector<double> tdlat, tdlon;
    std::vector<bool> tdvalid;
    ImU32 gc = IM_COL32(176, 170, 164, 255);
    ImU32 gm = IM_COL32(  0, 255,   0, 255);
    double atm_pressure = (whereami >= 0 && uses_rocky_map(cels[whereami]->type)) ? observer_pressure(static_cast<Planet*>(cels[whereami])) : 0;
    double atm_yellowing = 0;
    if (atm_pressure && view_mode == vm_horizon)
    {
        double zenith_rad = find_3D_angle(cel->viewrel, yaxis, center);
        atm_yellowing = Color::compute_atmospheric_yellowing(atm_pressure, zenith_rad);
    }

    CelestialObject *daylight_source = cel->get_light_center();
    Color daylight = Color::reflected_daylight(daylight_source, atm_yellowing);

    if (wireframe)
    {
        Color wcol = cls == class_star
            ? Color::color_from_star(0, (Star*)cel, cel->BV_color)
            : Color::color_from_planet(0, cel, planet_bv_correction);
        RGB3 wrgb = Color::rgb_from_color(wcol, -1);
        gc = IM_COL32(wrgb.r, wrgb.g, wrgb.b, 255);
    }

    bool prev_valid = false;
    bool dwh = false;

    if (cls == class_moon)
        dwh = (((Moon*)cel)->depth > zero_isnt_really_zero
            && ((Moon*)cel)->width > zero_isnt_really_zero
            && ((Moon*)cel)->height > zero_isnt_really_zero);

    // is_day and is_night are read after the mesh loop, by the polar-cap fill, which the comment
    // there describes as relying on "values left over from the last iteration" -- but the loop
    // can finish without ever reaching the branch that assigns them, and both are read again by
    // the sky blend inside it. Starting from full daylight is the neutral choice: it is what a
    // body with no light center already gets, and it keeps the cap the same colour as the disc it
    // sits on rather than whatever was on the stack.
    double equatorial_radius, vtheta, cos_theta, is_day = 1, is_night = 0;
    if (dwh)
        equatorial_radius = pow(((Moon*)cel)->depth * ((Moon*)cel)->width, 0.5) * .5;
    else
        equatorial_radius = cel->get_equatorial_radius();

    double lat, lon, z_cutoff = d + equatorial_radius * 0.2, obl = 1.0 - cel->effective_oblateness();

    if (!wireframe) spawn_texture_load(cel);

    horizon_angle = cel->get_horizon_angle();
    bool worth_using_map = (bloomrad_cache[cel->seqno] > 5);                // Only if the disc will be big enouh to see any details.

    int i360, latmin = 1e9, latmax = -1e9, lonmin = 1e9, lonmax = -1e9, nstep = wireframe ? 10 : 5;
    if (dragging || !use_gpu_disc)
    {
        for (i=0; i<=360; i+=nstep)
        {
            i360 = (i>=180 && lonmin<=0 && lonmax<180) ? (i - 360) : i;           // Catch if visible longitudes wrap around zero.
            prev_valid = false;
            for (j=-90; j<=90; j+=nstep)
            {
                // Match the longitude origin used by the textured mesh below.
                Point cursor = Point::from_ra_dec(fiftyseventh * i + _pi, fiftyseventh * j, dwh ? 1 : equatorial_radius, 0);

                if (dwh)
                {
                    cursor.x *= ((Moon*)cel)->width * .5;
                    cursor.y *= ((Moon*)cel)->height * .5;
                    cursor.z *= ((Moon*)cel)->depth * .5;
                }
                else cursor.y *= obl;
                cursor = rotate3D(cursor, center, yaxis, -cel->timeofday());

                cursor = rotate3D(cursor, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);
                cursor += cel->tmprel;
                vtheta = fabs(fmod(find_3D_angle(cursor, center, cel->tmprel), _pi*2));
                cursor = to_viewer_plane(cursor);
                if (cursor.magnitude() > z_cutoff)
                {
                    prev_valid = false;
                    continue;
                }
                if (airy_rock) cursor = refract_true_point(cursor);
                zdes = Cartesian2D(cursor, azimuth+azimuth_correction, altitude, zoom);
                if (zdes.x < -1e4 || zdes.y < -1e4 || prev.x < -1e4 || prev.y < -1e4)
                {
                    prev_valid = false;
                    continue;
                }

                if (vtheta < horizon_angle)
                {
                    if (i >= 180) i360 = i;

                    if (i360 < lonmin) lonmin = i360;
                    if (i360 > lonmax) lonmax = i360;

                    if (j < latmin) latmin = j;
                    if (j > latmax) latmax = j;
                }

                if (wireframe && (j > -80))
                {
                    int dx1 = dispcx + zdes.x * dispcx,
                        dy1 = dispcy + zdes.y * dispcx,
                        dx2 = dispcx + prev.x * dispcx,
                        dy2 = dispcy + prev.y * dispcx;

                    if (prev_valid)
                    {
                        wrapped_line(ImVec2(dx1, dy1), ImVec2(dx2, dy2), i?gc:gm, 1, io);
                        if (zdes.x > -1 && zdes.x < 1 && zdes.y > -1 && zdes.y < 1) cel->onscreen = true;
                    }
                }

                prev = zdes;
                prev_valid = true;
            }
        }
    }

    Map *map = cel->get_day_map();
    Map *nmap = cel->get_night_map();
    // Background generation publishes buffers before all their pixels are initialized.
    if (map && !map->is_complete()) map = nullptr;
    if (nmap && !nmap->is_complete()) nmap = nullptr;
    double night_illum = nmap ? 0 : starlight;
    CelestialObject *lightcen = cel->get_light_center();
    bool self_luminous = (lightcen == cel);
    const Point source_offset = lightcen ? lightcen->location.local_position - cel->location.local_position : Point();
    const double source_distance = source_offset.magnitude();
    const Point source_direction = source_distance > 0 ? source_offset * (1 / source_distance) : Point();
    const double solar_sine = source_distance > 0 ? std::min(1.0, lightcen->get_equatorial_radius() / source_distance) : 0;
    Color base_color = cls == class_star
        ? Color::color_from_star(4.2, (Star*)cel, cel->BV_color)
        : Color::color_from_planet(4.2, cel);
    RGB3 rgb = Color::rgb_from_color(base_color, -1), nrgb = {0,0,0};
    Point cursor, land;
    ImU32 imcol;

    double cpu_limb_a = 0, cpu_limb_b = 0;
    float cpu_wd_limb[16] = {};
    const RGB3 wd_base_rgb = rgb;
    if (self_luminous)
    {
        if (cel->typeclass() == class_star) ((Star*)cel)->limb_darkening_coefficients(cpu_limb_a, cpu_limb_b);
        else { cpu_limb_a = 0.49; cpu_limb_b = 0.21; }
        if (cls == class_star)
        {
            wd_limb_profile((Star*)cel, cpu_wd_limb);
            daylight = Color::color_from_magnitude_indices(0, -bv_correction + atm_yellowing);
            daylight.normalize(1);
            daylight.red = pow(daylight.red, 1.0 / 3);
            daylight.green = pow(daylight.green, 1.0 / 3);
            daylight.blue = pow(daylight.blue, 1.0 / 3);
            if (map && map->procedurally_generated)
            {
                const Color tint = Color::stellar_texture_tint((Star*)cel);
                daylight.red *= tint.red;
                daylight.green *= tint.green;
                daylight.blue *= tint.blue;
            }
        }
    }

    auto sphere_began = std::chrono::high_resolution_clock::now();
    double step = wireframe
            ? (fiftyseventh*15)
            : ( (worth_using_map && map)
                ? fmax(fmin(_pi*sphresolution/arad*fiftyseventh, fiftyseventh*15), fiftyseventh*0.2)
                : fiftyseventh * 3
              ),
        stepcoslat;
    int perline = 0;
    // Preserve subpixel positions when adjacent mesh rows project less than a pixel apart.
    double dx1, dy1, dx2, dy2;
    double polyr = 0, polyg = 0, polyb = 0, lum, lum1;
    l = 0;

    bool lonmin_crosses_zero = (lonmin <= 0 && lonmax < 180), filter_longitudes = ((lonmax - lonmin) <= 180);
    double latmin_rad = fiftyseventh * (latmin-5) - step, latmax_rad = fiftyseventh * (latmax+5) + step,
        lonmin_rad = fiftyseventh * lonmin, lonmax_rad = fiftyseventh * lonmax;
    double lon360;
    if (use_gpu_disc)
    {
        int r = draw_sphere_gpu(cel, arad);
        if (!r)
        {
            if (use_gpu_ring && (cls == class_planet || cls == class_moon)
                && ((Planet*)cel)->ring_radius > cel->get_equatorial_radius())
            {
                draw_ring_gpu(cel, arad);
            }
            return 0;
        }
        result = r;
    }
    else
    for (lat=-half_pi; lat <= half_pi; lat+=step)
    {
        if (lat < latmin_rad || lat > latmax_rad) continue;
        const int row_start = l;
        const int previous_start = row_start - perline;
        lastm = previous_start;
        prev_valid = false;
        stepcoslat = step / (cos(lat) + 0.1);
        for (lon=0; lon<=_pi*2; lon+=stepcoslat)
        {
            lon360 = lonmin_crosses_zero && lon > _pi ? (lon - _pi*2) : lon;
            if (filter_longitudes && (lon360 < (lonmin_rad - stepcoslat) || lon360 > (lonmax_rad + stepcoslat))) continue;
            elevation = (map && bs) ? (map->elevation_at(lat, lon)) : 0;
            land = Point::from_ra_dec(lon+_pi, lat, dwh ? 1 : (equatorial_radius + elevation), 0);

            if (dwh)
            {
                land.x *= ((Moon*)cel)->width  * .5;
                land.y *= ((Moon*)cel)->height * .5;
                land.z *= ((Moon*)cel)->depth  * .5;
                if (elevation) land.scale(land.magnitude()+elevation);          // TODO: This is a costly calculation - possible to streamline it?
            }
            else land.y *= obl;
            land = rotate3D(land, center, yaxis, -cel->timeofday());

            land = rotate3D(land, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);
            cursor = land + cel->tmprel;
            cursor = to_viewer_plane(cursor);
            if (cursor.magnitude() > z_cutoff)
            {
                todraw.push_back(ImVec2(0,0));
                tdvalid.push_back(false);
                tdland.push_back(center);
                tdlat.push_back(lat);
                tdlon.push_back(lon);
                l++;
                prev_valid = false;
                continue;
            }

            if (airy_rock) cursor = refract_true_point(cursor);
            zdes = Cartesian2D(cursor, azimuth+azimuth_correction, altitude, zoom);
            if (zdes.x < -1e4 || zdes.y < -1e4 || prev.x < -1e4 || prev.y < -1e4)
            {
                todraw.push_back(ImVec2(0,0));
                tdvalid.push_back(false);
                tdland.push_back(center);
                tdlat.push_back(lat);
                tdlon.push_back(lon);
                l++;
                prev_valid = false;
                continue;
            }

            {
                land += cel->location.local_position;
                vtheta = fabs(fmod(find_3D_angle(land, here.local_position, cel->location.local_position), _pi*2));
                if (!wireframe && vtheta > horizon_angle)
                {
                    todraw.push_back(ImVec2(-1e13, -2e13));
                    tdvalid.push_back(false);
                    tdland.push_back(center);
                    tdlat.push_back(lat);
                    tdlon.push_back(lon);
                }
                else
                {
                    dx1 = dispcx + zdes.x * dispcx;
                    dy1 = dispcy + zdes.y * dispcx;
                    dx2 = dispcx + prev.x * dispcx;
                    dy2 = dispcy + prev.y * dispcx;

                    if (view_mode == vm_skymap)
                    {
                        if (dx1 > dx2 + 1.9 * dispcx) dx2 += dispcx*2;
                        if (dx2 > dx1 + 1.9 * dispcx) dx1 += dispcx*2;
                        if (dy1 > dy2 + 1.9 * dispcy) dy2 += dispcy*2;
                        if (dy2 > dy1 + 1.9 * dispcy) dy1 += dispcy*2;
                    }

                    double yd = (dy1 - cel->drawny);
                    if (yd > result) result = yd;

                    ImVec2 v = ImVec2(dx1, dy1);
                    if (prev_valid)
                    {
                        if (wireframe) wrapped_line(v, ImVec2(dx2, dy2), gc, 1, io);
                        if (zdes.x > -1 && zdes.x < 1 && zdes.y > -1 && zdes.y < 1)
                        {
                            cel->onscreen = true;
                            if (dx1 < cel->drawnxmin) cel->drawnxmin = dx1;
                            if (dx1 > cel->drawnxmax) cel->drawnxmax = dx1;
                            if (dy1 < cel->drawnymin) cel->drawnymin = dy1;
                            if (dy1 > cel->drawnymax) cel->drawnymax = dy1;
                        }
                    }

                    todraw.push_back(v);
                    tdvalid.push_back(true);
                    // Also store 3D coordinates of each vertex.
                    tdland.push_back(land);
                    tdlat.push_back(lat);
                    tdlon.push_back(lon);

                    if (!wireframe && (lat>-half_pi) && !dragging && perline && l > row_start)
                    {
                        // Visible rows can start partway around the sphere. Match their stored
                        // longitudes instead of assuming an unclipped row starting at zero.
                        m = std::lower_bound(tdlon.begin() + previous_start,
                            tdlon.begin() + row_start, lon) - tdlon.begin();
                        if (m > previous_start && tdvalid[l-1] && m < row_start && tdvalid[m] && tdvalid[m-1])
                        {
                            double cos_vtheta = 1;
                            if (self_luminous)
                            {
                                // Quadratic law, identical to the GPU shader: pow(mu, 1/3) that
                                // was here tumbled to zero at the star's limb and that's not what we want.
                                cos_vtheta = fmax(0.0, cos(vtheta));
                                double om = 1.0 - cos_vtheta;
                                is_day = cpu_wd_limb[15] > 0 ? 1 : fmax(0.0, fmin(1.0, 1.0 - cpu_limb_a*om - cpu_limb_b*om*om));
                            }
                            else
                            {
                                // Shade based on the normal of the 3D coordinates of the polygon vertices instead of angle to sun and cel center.
                                Point normal = compute_normal(land, tdland[l-1], tdland[m]) + compute_normal(tdland[l-1], tdland[m-1], tdland[m]);
                                const Point radial = land - cel->location.local_position;
                                const auto dot = [](const Point& a, const Point& b)
                                {
                                    return a.x*b.x + a.y*b.y + a.z*b.z;
                                };
                                if (dot(normal, radial) < 0) normal = normal * -1;
                                const double radius = radial.magnitude(), normal_length = normal.magnitude();
                                cos_theta = radius > 0 ? dot(radial, source_direction) / radius : 0;
                                const double incidence = normal_length > 0 ? dot(normal, source_direction) / normal_length : cos_theta;
                                const double sun = terrain_solar_exposure(cos_theta,
                                    elevation / fmax(1.0, radius - elevation), solar_sine);
                                is_day = fmin(1.0, std::cbrt(fmax(0.0, incidence)) * sun + night_illum);
                            }

                            ImVec2 points[4];
                            points[0] = v;
                            points[1] = todraw[l-1];
                            points[2] = todraw[m-1];
                            points[3] = todraw[m];
                            double maplat = 0.25 * (lat + tdlat[l-1] + tdlat[m-1] + tdlat[m]);
                            double maplon = interpolate_angles(
                                interpolate_angles(lon, tdlon[l-1]),
                                interpolate_angles(tdlon[m-1], tdlon[m]));
                            if (map && is_day && worth_using_map) rgb = map->color_at(maplat, maplon-_pi);
                            if (cpu_wd_limb[15] > 0)
                            {
                                RGB3 surface = (map && worth_using_map) ? rgb : wd_base_rgb;
                                Color linear = wd_linear_from_srgb((uint32_t(surface.r) << 16) |
                                    (uint32_t(surface.g) << 8) | surface.b);
                                rgb = wd_srgb_from_linear(wd_limb_linear(cpu_wd_limb, linear, cos_vtheta));
                            }

                            if (view_mode == vm_skymap)
                            {
                                if (points[1].x > points[0].x + 1.9 * dispcx) points[0].x += dispcx*2;
                                if (points[2].x > points[0].x + 1.9 * dispcx) points[0].x += dispcx*2;
                                if (points[3].x > points[0].x + 1.9 * dispcx) points[0].x += dispcx*2;
                                if (points[0].x > points[1].x + 1.9 * dispcx) points[1].x += dispcx*2;
                                if (points[0].x > points[2].x + 1.9 * dispcx) points[2].x += dispcx*2;
                                if (points[0].x > points[3].x + 1.9 * dispcx) points[3].x += dispcx*2;

                                if (dy1 > dy2 + 1.9 * dispcy) dy2 += dispcy*2;
                                if (dy2 > dy1 + 1.9 * dispcy) dy1 += dispcy*2;
                            }

                            RGB3 rgblit = rgb;
                            rgblit.r = std::clamp(int(rgb.r*daylight.red), 0, 255);
                            rgblit.g = std::clamp(int(rgb.g*daylight.green), 0, 255);
                            rgblit.b = std::clamp(int(rgb.b*daylight.blue), 0, 255);

                            // The daylit contribution unconditionally, then the night map on top
                            // of it where there is any night to show. Written as an if/else
                            // before, which left polyr/g/b unassigned in one reachable case --
                            // a body that has a night map on a patch that is fully lit, where
                            // "is_night = 1.0 - is_day" comes out zero and the inner branch is
                            // skipped -- and the sky blend below then read them.
                            is_night = nmap ? (1.0 - is_day) : 0;
                            polyr = is_day*rgblit.r;
                            polyg = is_day*rgblit.g;
                            polyb = is_day*rgblit.b;
                            if (nmap && worth_using_map && is_night > 0)
                            {
                                nrgb = nmap->color_at(maplat, maplon-_pi);
                                polyr += is_night*nrgb.r;
                                polyg += is_night*nrgb.g;
                                polyb += is_night*nrgb.b;
                            }

                            if (!self_luminous && view_mode == vm_horizon)
                            {
                                if (sky_grad.find(dy1) != sky_grad.end())
                                {
                                    lum = sky_grad[dy1].luminance() * 0.003921569;
                                    lum1 = 1.0 - lum;
                                    polyr = fmin(255, lum1 * polyr + sky_grad[dy1].r);
                                    polyg = fmin(255, lum1 * polyg + sky_grad[dy1].g);
                                    polyb = fmin(255, lum1 * polyb + sky_grad[dy1].b);
                                }
                            }

                            imcol = IM_COL32(polyr, polyg, polyb, 255);

                            ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points, 4, imcol);
                            if (m > lastm+1 && m > previous_start+1 && tdvalid[m-2])
                            {
                                points[2] = todraw[m-2];
                                points[3] = todraw[m-1];
                                ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points, 4, imcol);
                            }
                            cel->onscreen = true;
                        }

                        lastm = m;
                    } // if not wireframe
                } // if within horizon angle
                l++;
            }

            prev = zdes;
            prev_valid = true;
        } // for lon

        perline = l - row_start;
    } // for lat

    if (!wireframe && !dragging && (l > perline*2))
    {
        auto points = std::make_unique<ImVec2[]>(perline);
        n = 0;
        for (i=0; i<perline; i++)
        {
            j = l-i-1;
            if (!tdvalid[j]) continue;
            points[n++] = todraw[j];
        }

        // Certain vars are left over from the last iteration; assume values are still good.
        ImU32 imcol = IM_COL32(is_day*rgb.r, is_day*rgb.g, is_day*rgb.b, 255);
        ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points.get(), n, imcol);
    }

    // Rings
    if ((cls == class_planet || cls == class_moon) && visible_ring_radius(*static_cast<Planet*>(cel), equatorial_radius) > 0)
    {
#if ALIENORUM_GPU_SPHERES
        // Analytic ray/plane impostor, matching the disc's own GPU treatment -- see
        // draw_ring_gpu() and sphere_impostor.cpp's "Ring impostor" section. Gated on
        // use_gpu_ring, not use_gpu_disc -- see that variable's own comment for why the two
        // have to be independent (skymap draws still keep the CPU polygon-mesh ring below
        // unconditionally, same as the disc does, since use_gpu_ring is false there too).
        if (use_gpu_ring)
        {
            draw_ring_gpu(cel, arad);
        }
        else
#endif
        {
        std::vector<ImVec2> todrawr;
        std::vector<bool> tdvalidr;
        l = 0;
        Point dust;
        Planet *pl = (Planet*)cel;
        const double visible_outer = visible_ring_radius(*pl, equatorial_radius);
        double ringsize = pl->ring_radius - equatorial_radius, ringd;
        if (ringsize <= 0)
        {
            std::cerr << "ERROR: Ring size less than equatorial radius for " << cel->name << std::endl << std::flush;
            throw 0xbadda7a;
        }

        // n (angular subdivisions) used to be implicitly bounded by `step`, which the
        // end-of-function adaptive throttle kept sane by measuring the CPU disc-mesh loop's
        // own render cost. With the disc now GPU-rendered (near-zero CPU cost) whenever
        // use_gpu_disc is true elsewhere in the app, that feedback loop no longer has anything
        // to react to on those frames, so `step` can drift far finer than the ring actually
        // requires on screen -- round(_pi*2/step)*13 was observed reaching ~9800, producing
        // 150,000+ AddConvexPolyFilled calls in a single frame. This CPU path is now only
        // reached while dragging or in skymap mode (see use_gpu_ring), but the cap is cheap
        // and correct there too, so it stays rather than special-casing it back out. Cap n by
        // the ring's actual apparent
        // size (arad, independent of the runaway step) instead: target roughly one quad per
        // 2px along the outer circumference. arad is a slope (~tan(angular_radius)*zoom), not
        // a pixel count -- dispcx converts it to one, same as the disc placement math further
        // up (e.g. "dx1 = dispcx + zdes.x * dispcx").
        double ring_outer_px = arad * dispcx * visible_outer / equatorial_radius;
        int n_cap = (int)fmax(24, fmin(3000, _pi * ring_outer_px));
        n = fmin((double)n_cap, round(_pi*2/step) * 13);
        m = fmax(4, fmin(result, round(_pi*2/step)/2));
        double step1 = (visible_outer - equatorial_radius) / m, step2 = _pi*2/n;

        Map *rmap = cel->ring_map, *rxmap = cel->ringx_map;
        rgb = {225, 208, 192};
        for (ringd = equatorial_radius; ringd <= visible_outer; ringd += step1)
        {
            // Map longitude starts at -pi; the radial profile must never wrap.
            const auto radial_longitude = [&](const Map* map)
            {
                const double fraction = map->procedurally_generated ? ringd / pl->ring_radius
                    : (ringd - equatorial_radius) / ringsize;
                return std::min(std::nextafter(_pi, 0.0), -_pi + 2 * _pi * fraction);
            };
            double ring_opacity = rxmap ? (255.0 * (1.0-pow((double)rxmap->color_at(0, radial_longitude(rxmap)).g/255, gossamer_rings))) : 0.5;
            if (rmap) rgb = rmap->color_at(0, radial_longitude(rmap));
            double lonlim = _pi*2+0.5*step2;

            for (lon=0; lon<lonlim; lon+=step2)
            {
                dust = Point::from_ra_dec(lon+_pi, 0, ringd, 0);

                dust = rotate3D(dust, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);
                dust += cel->tmprel;
                Point yardstick = center - dust;
                yardstick.scale(equatorial_radius*2);
                yardstick += dust;
                cursor = to_viewer_plane(dust);

                if (cursor.magnitude() > z_cutoff && cel->tmprel.get_distance_to_line(dust, yardstick) < equatorial_radius )
                {
                    todrawr.push_back(ImVec2(-1e29,-1e53));
                    tdvalidr.push_back(false);
                    l++;
                    prev_valid = false;
                    prev = zdes;
                    continue;
                }

                if (airy_rock) cursor = refract_true_point(cursor);
                zdes = Cartesian2D(cursor, azimuth+azimuth_correction, altitude, zoom);
                if (zdes.x < -1e4 || zdes.y < -1e4 || prev.x < -1e4 || prev.y < -1e4)
                {
                    todrawr.push_back(ImVec2(-1e29,-1e9));
                    tdvalidr.push_back(false);
                    l++;
                    prev_valid = false;
                    prev = zdes;
                    continue;
                }

                dx1 = dispcx + zdes.x * dispcx;
                dy1 = dispcy + zdes.y * dispcx;
                dx2 = dispcx + prev.x * dispcx;
                dy2 = dispcy + prev.y * dispcx;

                if (view_mode == vm_skymap)
                {
                    if (dx1 > dx2 + 1.9 * dispcx) dx2 += dispcx*2;
                    if (dx2 > dx1 + 1.9 * dispcx) dx1 += dispcx*2;
                    if (dy1 > dy2 + 1.9 * dispcy) dy2 += dispcy*2;
                    if (dy2 > dy1 + 1.9 * dispcy) dy1 += dispcy*2;
                }

                ImVec2 v = ImVec2(dx1, dy1);
                if (lon)
                {
                    if (prev_valid && wireframe)
                    {
                        wrapped_line(v, ImVec2(dx2, dy2), gc, 1, io);
                        if (zdes.x > -1 && zdes.x < 1 && zdes.y > -1 && zdes.y < 1) cel->onscreen = true;
                    }

                    if (prev_valid && !wireframe && !dragging)
                    {
                        m = l - n - 1;
                        if (m>=1 && tdvalidr[l-1] && tdvalidr[m] && tdvalidr[m-1])
                        {
                            is_day = (cel->tmprel.get_distance_to_line(dust, lightcen->tmprel) < equatorial_radius)
                                ? 0 : (0.15 + 0.44 * pl->amt_lit);

                            ImVec2 points[4];
                            points[0] = v;
                            points[1] = todrawr[l-1];
                            points[2] = todrawr[m-1];
                            points[3] = todrawr[m];
                            double polycx = 0.25 * (points[0].x + points[1].x + points[2].x + points[3].x),
                                   polycy = 0.25 * (points[0].y + points[1].y + points[2].y + points[3].y);
                            for (i=0; i<4; i++)
                            {
                                points[i].x += sgn(points[i].x-polycx);
                                points[i].y += sgn(points[i].y-polycy);
                            }

                            ImU32 imcol = IM_COL32(rgb.r * is_day * daylight.red,
                                rgb.g * is_day * daylight.green, rgb.b * is_day * daylight.blue, ring_opacity);
                            ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points, 4, imcol);

                            cel->onscreen = true;
                        } // if all vertices valid
                    } // if ready draw filled poly
                } // if lon

                todrawr.push_back(v);
                tdvalidr.push_back(true);
                prev_valid = true;
                prev = zdes;
                l++;
            }
        }
        } // else (CPU ring path)
    }

    auto sphere_finished = std::chrono::high_resolution_clock::now();
    auto sphere_elapsed = std::chrono::duration_cast<std::chrono::microseconds>(sphere_finished - sphere_began);

    if (!wireframe && cel->onscreen)
    {
        if (sphere_elapsed.count() >= (1.3e5*sphere_quality))
        {
            if (sphresolution < 0.2/sphere_quality)
            {
                sphresolution *= 1.3;
                if (sphere_elapsed.count() >= (3e5*sphere_quality)) sphresolution *= 2;
            }
            else if (!bugged)
            {
                std::cout << "System too slow! Texture rendering may be terrible." << std::endl;
                bugged = true;
            }
        }
        else if (sphere_elapsed.count() < (8e4*sphere_quality) && cel->type != star) sphresolution *= 0.9;
    }

    return result;
}

// Deterministic per-streak jitter. Keyed off the streak index rather than the clock so the
// corona keeps the same shape from frame to frame instead of shimmering.
static double flare_hash(int k)
{
    double s = sin(k * 12.9898 + 1e-4 * altitude) * 43758.5453 + azimuth;
    return s - floor(s);
}

// ImGui has no radial gradient, and stacking translucent discs leaves a hard edge at every
// disc, which is what made the halo read as a set of concentric rings. Drawing vertex-
// coloured annuli hands the falloff to the hardware interpolator, so it comes out smooth.
static void draw_radial_glow(ImVec2 c, double r_in, double r_out, RGB3 rgb,
    double peak_alpha, double falloff)
{
    if (r_out <= r_in || peak_alpha < 1.0) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const int nring = 16;
    int nseg = (int)fmin(64.0, fmax(24.0, r_out * 0.5));

    dl->AddCircleFilled(c, r_in, IM_COL32(rgb.r, rgb.g, rgb.b, (int)peak_alpha), 0);

    dl->PrimReserve(nring*nseg*6, nring*nseg*4);
    for (int i=0; i<nring; i++)
    {
        double f0 = (double)i/nring, f1 = (double)(i+1)/nring;
        double ra = r_in + (r_out-r_in)*f0, rb = r_in + (r_out-r_in)*f1;
        ImU32 ca = IM_COL32(rgb.r, rgb.g, rgb.b, (int)(peak_alpha*pow(1.0-f0, falloff)));
        ImU32 cb = IM_COL32(rgb.r, rgb.g, rgb.b, (int)(peak_alpha*pow(1.0-f1, falloff)));
        for (int s=0; s<nseg; s++)
        {
            double t0 = s*(_pi*2.0/nseg), t1 = (s+1)*(_pi*2.0/nseg);
            double x0 = cos(t0), y0 = sin(t0), x1 = cos(t1), y1 = sin(t1);
            unsigned int base = dl->_VtxCurrentIdx;
            dl->PrimWriteVtx(ImVec2(c.x + x0*ra, c.y + y0*ra), uv, ca);
            dl->PrimWriteVtx(ImVec2(c.x + x1*ra, c.y + y1*ra), uv, ca);
            dl->PrimWriteVtx(ImVec2(c.x + x1*rb, c.y + y1*rb), uv, cb);
            dl->PrimWriteVtx(ImVec2(c.x + x0*rb, c.y + y0*rb), uv, cb);
            dl->PrimWriteIdx((ImDrawIdx)(base+0));
            dl->PrimWriteIdx((ImDrawIdx)(base+1));
            dl->PrimWriteIdx((ImDrawIdx)(base+2));
            dl->PrimWriteIdx((ImDrawIdx)(base+0));
            dl->PrimWriteIdx((ImDrawIdx)(base+2));
            dl->PrimWriteIdx((ImDrawIdx)(base+3));
        }
    }
}

struct FlareDisc
{
    ImVec2 position;
    double radius;
    double xx = 1, xy = 0, yy = 1;
};

static FlareDisc projected_flare_disc(CelestialObject* body, double radius)
{
    const auto fade_in = [](double size, double start, double end)
    {
        const double t = std::clamp((size - start) / (end - start), 0.0, 1.0);
        return t*t*(3 - 2*t);
    };
    // Flare detail follows the apparent size in pixels on both sides of the point-to-disc switch.
    const FlareDisc round{ImVec2(body->drawnx, body->drawny), radius * fade_in(radius, .5, 4.0)};
    const double shape_weight = fade_in(radius, 1.0, 12.0);
    if (shape_weight == 0) return round;
    const Point axes = object_surface_axes(body);
    if (!(axes.x > 0 && axes.y > 0 && axes.z > 0) || (axes.x == axes.y && axes.y == axes.z)) return round;
    const auto stretch = [&](Point p) { return Point(p.x * axes.x, p.y * axes.y, p.z * axes.z); };
    const auto dot = [](Point a, Point b) { return a.x*b.x + a.y*b.y + a.z*b.z; };
    const Point viewer_position = to_viewer_plane(body->tmprel);
    const double focal_length = dispcx * zoom;
    Point horizontal, vertical;
    double dx = 0, dy = 0, depth = 1;
    ImVec2 position = round.position;
    double pixels = focal_length;
    if (view_mode == vm_skymap)
    {
        // The longitude and latitude gradients provide the local sky-map projection.
        const double flat_distance = hypot(viewer_position.x, viewer_position.z);
        if (!(flat_distance > std::max({axes.x, axes.y, axes.z}))) return round;
        const double distance = hypot(flat_distance, viewer_position.y);
        const double x = viewer_position.x / flat_distance, z = viewer_position.z / flat_distance;
        const double s = viewer_position.y / distance, c = flat_distance / distance;
        horizontal = stretch(viewer_direction_to_body(body, Point(z, 0, -x))) * (1 / flat_distance);
        vertical = stretch(viewer_direction_to_body(body, Point(x*s, -c, z*s))) * (1 / distance);
        pixels /= _pi;
    }
    else
    {
        const Point yawed = rotate3D(viewer_position, center, yaxis, -(azimuth + azimuth_correction));
        const Point camera = rotate3D(disc_uses_refraction() ? refract_true_point(yawed) : yawed, center, xaxis, altitude);
        if (!(camera.z > 0)) return round;

        const double inv_z = 1 / camera.z;
        const Point forward = stretch(camera_direction_to_body(body, Point(0, 0, 1))) * inv_z;
        depth -= forward.squared_magnitude();
        if (!(depth > 0)) return round;
        const double x = camera.x * inv_z, y = camera.y * inv_z;
        horizontal = stretch(camera_direction_to_body(body, Point(1, 0, 0))) * inv_z - forward * x;
        vertical = forward * y - stretch(camera_direction_to_body(body, Point(0, 1, 0))) * inv_z;

        // The perspective ellipse's center shifts away from the center of the body.
        // Working relative to the projected body center preserves precision for distant discs.
        dx = -dot(horizontal, forward) / depth;
        dy = -dot(vertical, forward) / depth;
        position = ImVec2(dispcx + (x + dx) * pixels, dispcy + (-y + dy) * pixels);
    }

    // The dual conic of the projected limb gives squared semi-axes as eigenvalues.
    const double xx = horizontal.squared_magnitude() / depth + dx*dx;
    const double yy = vertical.squared_magnitude() / depth + dy*dy;
    const double xy = dot(horizontal, vertical) / depth + dx*dy;
    const double separation = hypot(xx - yy, 2*xy);
    const double major = (xx + yy + separation) * .5, minor = (xx + yy - separation) * .5;
    if (!(minor > 0) || !std::isfinite(major)) return round;
    const double angle = .5 * atan2(2*xy, xx - yy);
    const double s = sin(angle), c = cos(angle);
    const double compression = shape_weight * (1 - sqrt(minor / major));
    const ImVec2 flare_center(round.position.x + shape_weight * (position.x - round.position.x),
        round.position.y + shape_weight * (position.y - round.position.y));
    const double flare_radius = round.radius + shape_weight * (pixels * sqrt(major) - round.radius);
    return {flare_center, flare_radius, 1 - compression*s*s, compression*s*c, 1 - compression*c*c};
}

static double flare_base_length(double strength)
{
    return max_bloomrad * 1.5 + strength * 1.1;
}

static bool flare_reaches_viewport(const FlareDisc& disc, double base_length)
{
    const double extent = std::max(0.0, disc.radius) * 1.2 + base_length * 1.5;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const ImVec2 at = disc.position;
    return at.x + extent >= 0 && at.y + extent >= 0
        && at.x - extent <= screen.x && at.y - extent <= screen.y;
}

// Faint point sources get diffraction spikes. Brighter and resolved sources get a halo
// and fine rays, stretched together by the projected shape of the disc.
static void draw_flare(double flare, Color col, double vmag, const FlareDisc& disc)
{
    const ImVec2 at = disc.position;
    const double disc_px = disc.radius;

    if (whtbkgd)
    {
        if (flare > 53.81) flare = 53.81;               // ogranichit' blik v meste oshibki
    }
    if (view_mode == vm_model)
    {
        if (flare > 29) flare = 29;
    }

    // An object viewed from zero distance (e.g. the Sun as seen from the Sun) makes
    // viewer_magnitude() divide by r*r = 0 and return -Infinity, which turns every
    // channel of col Infinite. 255/Infinity is a well-defined 0, but Infinite*0 is NaN,
    // and casting NaN to int is undefined behavior -- it does not clamp, it corrupts the
    // packed color's bits (verified: INT_MIN on this build), so a shape that size no
    // longer paints garbage over a small area, it paints garbage over most of the screen.
    if (!std::isfinite(flare) || !std::isfinite(vmag) || !std::isfinite(disc_px)
        || !std::isfinite(col.red) || !std::isfinite(col.green) || !std::isfinite(col.blue))
        return;

    double divisor = 255.0 / fmax(fmax(col.blue, col.red), col.green);
    RGB3 rgb;
    rgb.r = (int)(col.red * divisor);
    rgb.g = (int)(col.green* divisor);
    rgb.b = (int)(col.blue * divisor);
    if (whtbkgd) rgb.invert_luminance();

    const double base_len = flare_base_length(flare);
    if (!flare_reaches_viewport(disc, base_len)) return;
    auto* draw = ImGui::GetBackgroundDrawList();
    const int first_vertex = draw->VtxBuffer.Size;
    auto draw_streak = [&](double ang, double from_r, double to_r, double halfwidth, ImU32 c)
    {
        double dx = cos(ang), dy = sin(ang), px = -dy, py = dx;
        ImVec2 base_a(at.x + dx*from_r + px*halfwidth, at.y + dy*from_r + py*halfwidth);
        ImVec2 base_b(at.x + dx*from_r - px*halfwidth, at.y + dy*from_r - py*halfwidth);
        ImVec2 tip(at.x + dx*to_r, at.y + dy*to_r);
        draw->AddTriangleFilled(base_a, base_b, tip, c);
    };

    // Four rays around magnitude -10 and dimmer, when zoomed, filling in to a full circle if too bright.
    double fill = (vmag > -10.0) ? 0.0 : fmin(1.0, (-10.0 - vmag) / 16.0);

    // Glare scatters into a haze either because the source is overwhelmingly bright or
    // because its disc is resolved enough that it stops behaving like a point. Brightness
    // is what dominates: the Sun hazes over even when its disc is only a few pixels wide.
    // Ramps in smoothly from magnitude -1 so Venus and Jupiter pick up a slight haze while
    // the Moon and Sun saturate it.
    double glare = fmax(0.0, -1.0 - vmag);
    double haze = fmin(1.0, fmax(disc_px / 12.0, 1.0 - exp(-glare / 7.0)));

    if (haze > 0.01)
    {
        double halo_span = disc_px * 0.8 + base_len * 0.7;
        draw_radial_glow(at, fmax(1.0, disc_px * 0.85), disc_px/3 + halo_span, rgb,
            230.0 * haze, 2.2);

        // Fine radiating streaks. These are what keep the corona from reading as circles:
        // each one starts at the limb and runs out to its own length, so the glow frays.
        // The angle jitter is wider than one slot so streaks clump and leave gaps instead
        // of landing on an even spoke pattern.
        const int nfine = 128;
        double corona_len = base_len * (0.55 + 0.85 * haze);
        for (int k=0; k<nfine; k++)
        {
            double h1 = flare_hash(k), h2 = flare_hash(k + 977), h3 = flare_hash(k + 3121);
            int a = (int)(30.0 * haze * (0.25 + 0.75 * h2));
            if (a < 1) continue;
            ImU32 scol = IM_COL32(rgb.r, rgb.g, rgb.b, a);
            double ang = (k + (h3 - 0.5) * 1.7) * (_pi * 2.0 / nfine);
            draw_streak(ang, disc_px * 0.7, disc_px + corona_len * (0.18 + 0.82 * pow(h1, 1.8)),
                0.6 + 1.2 * h2, scol);
        }
    }

    // Diffraction spikes. Each is a stack of triangles of growing length, so the overlap
    // piles up into a bright base that tapers toward the tip. Haze both dims these and
    // fattens them, which is what turns a hard cross into a soft blur.
    // Spikes belong to small point sources examined closely. A wide field washes them out,
    // and so does a resolved disc, so they fade in with zoom and out with haze.
    double zf = 0.1 + 0.9 * fmin(1.0, log(fmax(1.0, zoom)) / log(24.0));
    double spike_str = pow(1.0 - haze * 0.9, 1.6) * zf;
    if (spike_str > 0.02 && view_mode != vm_model)
    {
        const int nslots = npointedstar * floor(25/npointedstar), primod = nslots / npointedstar, nlayers = 5;

        // Off cardinal/diagonal so the four points don't look like a cross.
        const double spike_rotation = azimuth - 0.3 * altitude; // 25.0 * fiftyseventh;
        double ray_len = base_len * (1.0 - 0.5 * haze);
        double halfwidth_base = (1.7 + flare * 0.006) * (1.0 + 2.5 * haze);
        double priwt = (zoom < 9) ? 0.0 : fmin(1, (zoom-4)/16);
        for (int k=0; k<nslots; k++)
        {
            bool primary = !(k % primod);
            double weight;
            if (primary) weight = priwt;
            else if (!(k % 3)) weight = fill;                    // diagonals fill in first
            else weight = fmax(0.0, fill * 2.0 - 1.0);           // the rest arrive last
            if (weight < 0.01) continue;

            int a = (int)(105.0 * weight * spike_str);
            if (a < 1) continue;
            ImU32 fcol = IM_COL32(rgb.r, rgb.g, rgb.b, a);

            // A little length variation so the corona does not look mechanically even.
            double vary = 0.78 + 0.22 * (double)((k * 7) % 5) / 4.0;
            double len = ray_len * vary * (primary ? 1.0 : 0.55);
            double halfwidth = halfwidth_base * (primary ? 1.0 : 0.7);
            double ang = k * (_pi * 2.0 / nslots) + spike_rotation;

            for (int j=1; j<=nlayers; j++)
            {
                double frac = (double)j / nlayers;
                draw_streak(ang, 0, len*frac, halfwidth * (1.0 - 0.55*frac), fcol);
            }
        }
    }
    if (disc.xx != 1 || disc.xy != 0 || disc.yy != 1)
    {
        for (int i = first_vertex; i < draw->VtxBuffer.Size; ++i)
        {
            auto& p = draw->VtxBuffer[i].pos;
            const double x = p.x - at.x, y = p.y - at.y;
            p = ImVec2(at.x + disc.xx*x + disc.xy*y, at.y + disc.xy*x + disc.yy*y);
        }
    }
}

// The corona, and the only circumstance under which anyone has ever seen it: a star's own
// photosphere covered by something. It is roughly a millionth as bright as the disc it
// surrounds, so it is not that the corona appears during totality -- it is there always, and
// totality is merely the one time the glare stops drowning it.
//
// Drawn before the eclipsing body's own disc, which is nearer and therefore drawn later, and so
// paints over the inner part of this and leaves the ring. `obsc` decides everything: the ramp
// below keeps the corona invisible until the covering is nearly complete, since even one percent
// of the photosphere still showing is thousands of times brighter than the whole corona. That
// same cutoff is why an annular eclipse -- which never exceeds it, the moon being too far away
// to cover the disc at all -- correctly shows nothing.
static void draw_corona(ImVec2 at, double sun_px, double obsc, double BV)
{
    if (whtbkgd) return;
    if (!std::isfinite(sun_px) || !std::isfinite(obsc) || sun_px <= 0) return;

    double strength = pow(fmax(0.0, fmin(1.0, (obsc - 0.97) / 0.03)), 1.5);
    if (strength < 0.02) return;

    // Pearl white, barely carrying the star's own hue: the corona is hot enough that its light
    // is essentially the star's, scattered by free electrons, which is a grey process.
    Color col = Color::color_from_magnitude_indices(0, BV);
    col.normalize(1);
    RGB3 rgb;
    rgb.r = (int)(255 * (0.82 + 0.18*col.red));
    rgb.g = (int)(255 * (0.82 + 0.18*col.green));
    rgb.b = (int)(255 * (0.82 + 0.18*col.blue));

    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    double r_in = fmax(2.0, sun_px);

    // Two overlapping falloffs rather than one: the inner corona is bright and tight against the
    // limb, the outer faint and reaching several radii out, and a single exponent cannot be both.
    draw_radial_glow(at, r_in*1.01, r_in*2.2, rgb, 150.0*strength, 2.6);
    draw_radial_glow(at, r_in*1.01, r_in*5.0, rgb, 28.0*strength, 1.7);

    // Curved bundles of fine filaments, with transparent edges and fading ends.
    // The pattern is independent of time and camera orientation.
    const auto pattern = [](int index)
    {
        const double value = sin(index * 12.9898 + 0.137) * 43758.5453;
        return value - floor(value);
    };
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    constexpr int bundles = 96, filaments = 3, steps = 24;
    for (int k = 0; k < bundles; ++k)
    {
        const double h1 = pattern(k * 13 + 5), h2 = pattern(k * 29 + 71);
        const double h3 = pattern(k * 7 + 311), h4 = pattern(k * 19 + 43);
        const double angle = (k + (h3 - .5) * .8) * (2 * _pi / bundles);
        const double reach = r_in * (.65 + 3.8 * h1 * h1)
            * (.8 + .2 * cos(2 * angle - .7));
        const double bend = (h4 - .5) * .70;
        for (int strand = 0; strand < filaments; ++strand)
        {
            const double spread = (strand - 1) * (.009 + .012 * h2);
            const double width = r_in * (.008 + .013 * h2) * (strand == 1 ? 1.35 : .65);
            const double peak = strength * (24 + 38 * h2) * (strand == 1 ? .8 : .55);
            dl->PrimReserve(steps * 12, (steps + 1) * 3);
            const unsigned int first = dl->_VtxCurrentIdx;
            for (int row = 0; row <= steps; ++row)
            {
                const double t = double(row) / steps;
                const double radius = r_in * .985 + reach * t;
                const double theta = angle + bend * (1 - exp(-3 * t))
                    + spread * (1 - .65 * t) + .012 * sin(7 * t + h3 * 6) * t;
                const double halfwidth = width * (.7 + .6 * sin(_pi * t)) * (1 - .7 * t);
                const double opacity = peak * exp(-1.2 * t) * pow(1 - t, 1.3);
                for (int side = -1; side <= 1; ++side)
                {
                    const ImVec2 vertex(at.x + cos(theta) * radius - sin(theta) * halfwidth * side,
                        at.y + sin(theta) * radius + cos(theta) * halfwidth * side);
                    const int alpha = side == 0 ? int(opacity) : 0;
                    dl->PrimWriteVtx(vertex, uv,
                        IM_COL32(rgb.r, rgb.g, rgb.b, alpha));
                }
                if (row == 0) continue;
                const unsigned int previous = first + (row - 1) * 3;
                for (int side = 0; side < 2; ++side)
                {
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(previous + side));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(previous + side + 1));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(previous + side + 4));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(previous + side));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(previous + side + 4));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(previous + side + 3));
                }
            }
        }
    }

    // The chromosphere: a thin, reddish rim with a few bright prominences (Baily's beads). The color comes from
    // lines of hydrogen and helium, not thermal blackbody, so it does not change with temperature or star color.
    int bailyr = 255, bailyg = 62, bailyb = 40;
    int lbr = bailyr, lbg = bailyg, lbb = bailyb;
    float ringsz = r_in*1.02, steepness = 1.13;           // steepness must be more than 1 no matter what
    // ImU32 fire = IM_COL32(bailyr, bailyg, bailyb, (int)(210*strength));
    // dl->AddCircle(at, r_in*1.02, fire, 0, fmax(1.0, r_in*0.035));
    for (; ringsz > r_in; ringsz -= 0.5)
    {
        ImU32 fire = IM_COL32(lbr, lbg, lbb, (int)(210*strength));
        dl->AddCircle(at, ringsz, fire, 0);
        // lbr starts out at 255 so don't try to increase it.
        lbg = std::min(255, (int)(lbg*steepness));
        lbb = std::min(255, (int)(lbb*steepness));
    }
    for (int k = 0; k < 10; k++)
    {
        double h1 = flare_hash(k*97 + 17), h2 = flare_hash(k*41 + 233);
        if (h2 < 0.35) continue;                        // not every eclipse gets five of them
        double ang = h1 * _pi * 2.0;
        double reach = r_in * (0.019 + 0.038*h2);

        lbr = bailyr; lbg = bailyg; lbb = bailyb;
        float beadsz = fmax(1.0, reach);
        ImVec2 bailyxy = ImVec2(at.x + cos(ang)*(r_in + reach*0.5), at.y + sin(ang)*(r_in + reach*0.5));
        for (; beadsz > 0.5; beadsz -= 0.5)
        {
            dl->AddCircleFilled(bailyxy, beadsz, IM_COL32(lbr, lbg, lbb, (int)(190*strength)), 0);
            // lbr starts out at 255 so don't try to increase it.
            lbg = std::min(255, (int)(lbg*steepness));
            lbb = std::min(255, (int)(lbb*steepness));
        }
    }
}

int draw_satellite_icon(ImVec2 xycoord, ImU32 satcol)
{
    // Satellite icons.
    ImVec2 antenna_top              = ImVec2(xycoord.x,                                             xycoord.y - antenna_height  );
    ImVec2 panel_left_stem          = ImVec2(xycoord.x - antenna_height,                            xycoord.y                   );
    ImVec2 panel_right_stem         = ImVec2(xycoord.x + antenna_height,                            xycoord.y                   );
    ImVec2 panel_left_topprox       = ImVec2(xycoord.x - antenna_height + panel_tilt,               xycoord.y - antenna_height  );
    ImVec2 panel_left_topdist       = ImVec2(xycoord.x - antenna_height + panel_tilt - panel_width, xycoord.y - antenna_height  );
    ImVec2 panel_left_botprox       = ImVec2(xycoord.x - antenna_height - panel_tilt,               xycoord.y + antenna_height  );
    ImVec2 panel_left_botdist       = ImVec2(xycoord.x - antenna_height - panel_tilt - panel_width, xycoord.y + antenna_height  );
    ImVec2 panel_right_topprox      = ImVec2(xycoord.x + antenna_height + panel_tilt,               xycoord.y - antenna_height  );
    ImVec2 panel_right_topdist      = ImVec2(xycoord.x + antenna_height + panel_tilt + panel_width, xycoord.y - antenna_height  );
    ImVec2 panel_right_botprox      = ImVec2(xycoord.x + antenna_height - panel_tilt,               xycoord.y + antenna_height  );
    ImVec2 panel_right_botdist      = ImVec2(xycoord.x + antenna_height - panel_tilt + panel_width, xycoord.y + antenna_height  );

    ImGui::GetBackgroundDrawList()->AddLine(xycoord, antenna_top, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_left_stem, panel_right_stem, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_left_topprox, panel_left_topdist, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_left_botdist, panel_left_topdist, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_left_botdist, panel_left_botprox, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_left_topprox, panel_left_botprox, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_right_topprox, panel_right_topdist, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_right_botdist, panel_right_topdist, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_right_botdist, panel_right_botprox, satcol, 1);
    ImGui::GetBackgroundDrawList()->AddLine(panel_right_topprox, panel_right_botprox, satcol, 1);

    return antenna_height + panel_tilt + panel_width;
}

double global_magshift;

static double galaxy_surface_intensity(double f, double t, double T, bool barred)
{
    if (T < 0)
    {
        return pow(fmax(0.0, 1.0 - f), 3.4);
    }

    // Pitch angle: about 8 degrees at S0a, opening to roughly 29 by Sd. Arms are logarithmic
    // spirals, so a constant pitch means theta advances with the logarithm of the radius.
    double pitch = (8.0 + 2.6 * fmin(fmax(T, 0.0), 8.0)) * fiftyseventh;

    // The bulge shrinks along the sequence: prominent in an Sa, barely there in an Sd.
    double bulge = fmax(0.05, 0.60 - 0.07 * T) * exp(-f / 0.09);
    double disc = pow(fmax(0.0, 1.0 - f), 2.2);

    double fc = fmax(f, 0.14);                      // the winding runs away as f approaches zero
    double phi = t - log(fc) / tan(pitch);
    double arm = pow(0.5 + 0.5 * cos(2.0 * phi), 2.0);

    // Suppressed inside the bulge, and faded out towards the late types, whose arms break up into
    // patches rather than continuing as a two-armed pattern.
    double inner = fmin(1.0, fmax(0.0, (f - 0.10) / 0.16));
    double late = fmin(1.0, fmax(0.0, 1.0 - (T - 6.0) / 4.0));
    double val = bulge + disc * (0.30 + 0.95 * inner * late * arm);

    if (barred)
    {
        // A quartic in f gives the bar a definite end rather than a fade, which is what makes it
        // read as a bar; the width term is measured across it, hence sin(t)*f.
        double along = exp(-pow(f / 0.34, 4.0));
        double across = exp(-pow(sin(t) * f / 0.055, 2.0));
        val += 0.55 * along * across;
    }

    return val;
}

static double draw_galaxy(CelestialObject* cel, double appmag)
{
    Galaxy *g = (Galaxy*)cel;
    if (!(g->volumetric_mean_radius > 0) && !(g->angular_diameter > 0 && cel->distance > 0))
    {
        return 0;
    }
    if (inside_galaxy_idx == cel->seqno)
    {
        return 0;
    }
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    if (!(g->volumetric_mean_radius > 0))
        g->volumetric_mean_radius = cel->distance * g->angular_diameter * 0.5;
    if (!(g->volumetric_mean_radius > 0))
    {
        return 0;
    }

    bool is_spheroid = g->is_spheroidal_or_elliptical();

    Point los = cel->tmprel;
    double los_len = los.magnitude();

    const auto axes = galaxy_disk_axes(*g);
    const Point e1 = axes.first;
    const Point e2 = axes.second;

    Point pole = compute_normal(center, e1, e2);
    pole.scale(1.0);

    Point u1, u2;
    double a_rad = g->volumetric_mean_radius;
    double b_rad = a_rad;
    if (is_spheroid)
    {
        Point vhat = (los_len > 0) ? (center - los) : zaxis;
        vhat.scale(1.0);

        double costheta = fmax(-1.0, fmin(1.0, vhat.x * pole.x + vhat.y * pole.y + vhat.z * pole.z));
        double sintheta_sq = fmax(0.0, 1.0 - costheta * costheta);

        double q = g->axis_ratio;
        q = fmax(0.05, fmin(1.0, q > 0 ? q : 1.0));
        b_rad = a_rad * sqrt(costheta * costheta + q * q * sintheta_sq);

        u1 = compute_normal(center, pole, vhat);
        if (u1.magnitude() < 1e-6)
        {
            u1 = e1 - vhat * (e1.x * vhat.x + e1.y * vhat.y + e1.z * vhat.z);
            if (u1.magnitude() < 1e-6)
            {
                u1 = e2 - vhat * (e2.x * vhat.x + e2.y * vhat.y + e2.z * vhat.z);
            }
        }
        u1.scale(1);

        u2 = compute_normal(center, vhat, u1);
        u2.scale(1);
    }

    const int kMaxSeg = 72;
    double current_dist = cel->tmprel.magnitude();
    double current_ang_diam = (current_dist > 0) ? (2.0 * g->volumetric_mean_radius / current_dist) : g->angular_diameter;
    double est_px = current_ang_diam * zoom * dispcx;
    int nseg = (int)fmin((double)kMaxSeg, fmax(12.0, est_px * 1.1));
    int nring = (int)fmin(18.0, fmax(4.0, est_px * 0.25));

    double xmin = 1e30, xmax = -1e30, ymin = 1e30, ymax = -1e30;
    ImVec2 rim[kMaxSeg];
    for (int s = 0; s < nseg; s++)
    {
        double t = s * (_pi * 2.0 / nseg);
        Point p;
        if (is_spheroid)
        {
            p = cel->tmprel + (u1 * (a_rad * cos(t))) + (u2 * (b_rad * sin(t)));
        }
        else
        {
            p = cel->tmprel + (e1 * (g->volumetric_mean_radius * cos(t))) + (e2 * (g->volumetric_mean_radius * sin(t)));
        }
        p = to_viewer_plane(p);
        if (airy_rock)
        {
            p = refract_true_point(p);
        }
        Cartesian2D z = Cartesian2D(p, azimuth + azimuth_correction, altitude, zoom);
        rim[s] = ImVec2(dispcx + z.x * dispcx, dispcy + z.y * dispcx);
        if (z.x < -1e4 || z.y < -1e4)
        {
            continue;                 // behind the camera
        }
        if (rim[s].x < xmin)
        {
            xmin = rim[s].x;
        }
        if (rim[s].x > xmax)
        {
            xmax = rim[s].x;
        }
        if (rim[s].y < ymin)
        {
            ymin = rim[s].y;
        }
        if (rim[s].y > ymax)
        {
            ymax = rim[s].y;
        }
    }

    double wide = xmax - xmin, tall = ymax - ymin, sz3 = sqrt(wide*wide+tall*tall)/3;
    // std::cout << cel->name << " wide=" << wide << " tall=" << tall << std::endl;
    if (wide < 1.5 && tall < 1.5)
    {
        return 0;                     // smaller than a pixel: the point path has it
    }
    if (xmax < 0 || ymax < 0 || xmin > dispcx*2 || ymin > dispcy*2)
    {
        return 0;
    }

    if (cel->onscreen && sz3 > bigcel_sz)
    {
        biggest_cel = cel;
        bigcel_sz = sz3;
    }

    // Total flux spread over the projected area, then a cap so a big nearby galaxy stays readable.
    double area = fmax(4.0, _pi * wide * tall * 0.25);
    double total = pow(magnbase, -appmag) * global_brightness * zoom * zoom * 1e+4;
    double peak = fmin(210.0, pow(total / area, global_inverse_gamma) * 255.0);
    if (peak < 2.0)
    {
        return 0;
    }

    Color col = Color::color_from_planet(0, cel);
    col.normalize(255);
    RGB3 rgb((unsigned char)col.red, (unsigned char)col.green, (unsigned char)col.blue);

    // Type drives the whole pattern; an unknown one is treated as a middling spiral rather than
    // as an elliptical, since that is the commoner shape and the safer-looking mistake.
    double T = g->T_known ? g->morphological_T : (is_spheroid ? -3.0 : 3.0);

    // The RC3 spells the family in the third character of its type string: A unbarred, B barred,
    // X intermediate. The UNGC's own short forms ("Im", "Sph") have nothing there, hence the
    // length check.
    bool barred = (strlen(g->morph_type) > 2 && g->morph_type[2] == 'B');

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    ImVec2 mid(dispcx + 0, dispcy + 0);
    {
        Point p = to_viewer_plane(cel->tmprel);
        if (airy_rock) p = refract_true_point(p);
        Cartesian2D z = Cartesian2D(p, azimuth + azimuth_correction, altitude, zoom);
        mid = ImVec2(dispcx + z.x * dispcx, dispcy + z.y * dispcx);
    }

    // PrimReserve commits the vertex and index counts up front, so any quad the loop below skips
    // would leave four vertices and six indices of uninitialised buffer behind it -- stale geometry
    // from an earlier frame, drawn with whatever colours happened to still be sitting in it. That
    // showed up as black-and-white wedges and stray slivers over whatever else was on screen, most
    // visibly over the bright objects, which is a long way from the galaxy that actually caused it.
    // The test depends only on the segment, not the ring, so count the survivors once and reserve
    // exactly those.
    int nvalid = 0;
    for (int s = 0; s < nseg; s++)
    {
        int s1 = (s + 1) % nseg;
        if (rim[s].x < -1e4 || rim[s].y < -1e4 || rim[s1].x < -1e4 || rim[s1].y < -1e4)
        {
            continue;
        }
        nvalid++;
    }
    if (!nvalid)
    {
        return 0;
    }

    if (performance_enabled(67)) dl->PushClipRect(ImVec2(0, 0), ImVec2(dispcx * 2, horizon_background_clip_y()), true);
    GLuint tex_id = gputex_galaxy_faceon(cel->name);
    if (tex_id)
    {
        const ImVec4 crop = gputex_galaxy_faceon_crop(cel->name);
        const auto texture_uv = [&](float u, float v)
        {
            return ImVec2((u-crop.x)/crop.z, (v-crop.y)/crop.w);
        };
        dl->PushTexture((ImTextureID)(intptr_t)tex_id);
        dl->PrimReserve(nring * nvalid * 6, nring * nvalid * 4);
        int alpha_val = (int)fmin(255.0, fmax(0.0, peak));
        ImU32 vcol = IM_COL32(255, 255, 255, alpha_val);

        for (int r = 0; r < nring; r++)
        {
            double f0 = (double)r / nring;
            double f1 = (double)(r + 1) / nring;
            for (int s = 0; s < nseg; s++)
            {
                int s1 = (s + 1) % nseg;
                if (rim[s].x < -1e4 || rim[s].y < -1e4 || rim[s1].x < -1e4 || rim[s1].y < -1e4)
                {
                    continue;
                }

                ImVec2 a0(mid.x + (rim[s ].x - mid.x) * f0, mid.y + (rim[s ].y - mid.y) * f0);
                ImVec2 a1(mid.x + (rim[s1].x - mid.x) * f0, mid.y + (rim[s1].y - mid.y) * f0);
                ImVec2 b1(mid.x + (rim[s1].x - mid.x) * f1, mid.y + (rim[s1].y - mid.y) * f1);
                ImVec2 b0(mid.x + (rim[s ].x - mid.x) * f1, mid.y + (rim[s ].y - mid.y) * f1);

                double t0 = s * (_pi * 2.0 / nseg);
                double t1 = s1 * (_pi * 2.0 / nseg);

                ImVec2 uv_a0 = texture_uv((float)(0.5 + 0.5 * f0 * cos(t0)), (float)(0.5 + 0.5 * f0 * sin(t0)));
                ImVec2 uv_a1 = texture_uv((float)(0.5 + 0.5 * f0 * cos(t1)), (float)(0.5 + 0.5 * f0 * sin(t1)));
                ImVec2 uv_b1 = texture_uv((float)(0.5 + 0.5 * f1 * cos(t1)), (float)(0.5 + 0.5 * f1 * sin(t1)));
                ImVec2 uv_b0 = texture_uv((float)(0.5 + 0.5 * f1 * cos(t0)), (float)(0.5 + 0.5 * f1 * sin(t0)));

                unsigned int base = dl->_VtxCurrentIdx;
                dl->PrimWriteVtx(a0, uv_a0, vcol);
                dl->PrimWriteVtx(a1, uv_a1, vcol);
                dl->PrimWriteVtx(b1, uv_b1, vcol);
                dl->PrimWriteVtx(b0, uv_b0, vcol);
                dl->PrimWriteIdx((ImDrawIdx)(base + 0));
                dl->PrimWriteIdx((ImDrawIdx)(base + 1));
                dl->PrimWriteIdx((ImDrawIdx)(base + 2));
                dl->PrimWriteIdx((ImDrawIdx)(base + 0));
                dl->PrimWriteIdx((ImDrawIdx)(base + 2));
                dl->PrimWriteIdx((ImDrawIdx)(base + 3));
            }
        }
        dl->PopTexture();
    }
    else
    {
        // Alpha now varies with the segment as well as the ring, so it is worked out per vertex of the
        // (nring+1) x nseg lattice once and reused by the four quads that meet at each.
        std::vector<unsigned char> lattice((nring + 1) * nseg);
        for (int r = 0; r <= nring; r++)
        {
            double f = (double)r / nring;
            for (int s = 0; s < nseg; s++)
            {
                double v = galaxy_surface_intensity(f, s * (_pi * 2.0 / nseg), T, barred) * peak;
                lattice[r * nseg + s] = (unsigned char)fmin(255.0, fmax(0.0, v));
            }
        }
        #define galaxy_vtx_col(rho, sigma) IM_COL32(rgb.r, rgb.g, rgb.b, lattice[(rho)*nseg + (sigma)])

        dl->PrimReserve(nring * nvalid * 6, nring * nvalid * 4);
        for (int r = 0; r < nring; r++)
        {
            double f0 = (double)r / nring, f1 = (double)(r + 1) / nring;
            int r1 = r + 1;
            for (int s = 0; s < nseg; s++)
            {
                int s1 = (s + 1) % nseg;
                if (rim[s].x < -1e4 || rim[s].y < -1e4 || rim[s1].x < -1e4 || rim[s1].y < -1e4)
                {
                    continue;
                }
                // Each rim point scaled towards the centre gives the inner rings for free, and keeps
                // them concentric in SCREEN space, which is what the projected disc actually is.
                ImVec2 a0(mid.x + (rim[s ].x - mid.x) * f0, mid.y + (rim[s ].y - mid.y) * f0);
                ImVec2 a1(mid.x + (rim[s1].x - mid.x) * f0, mid.y + (rim[s1].y - mid.y) * f0);
                ImVec2 b1(mid.x + (rim[s1].x - mid.x) * f1, mid.y + (rim[s1].y - mid.y) * f1);
                ImVec2 b0(mid.x + (rim[s ].x - mid.x) * f1, mid.y + (rim[s ].y - mid.y) * f1);
                unsigned int base = dl->_VtxCurrentIdx;
                dl->PrimWriteVtx(a0, uv, galaxy_vtx_col(r,   s ));
                dl->PrimWriteVtx(a1, uv, galaxy_vtx_col(r,   s1));
                dl->PrimWriteVtx(b1, uv, galaxy_vtx_col(r1, s1));
                dl->PrimWriteVtx(b0, uv, galaxy_vtx_col(r1, s ));
                dl->PrimWriteIdx((ImDrawIdx)(base + 0));
                dl->PrimWriteIdx((ImDrawIdx)(base + 1));
                dl->PrimWriteIdx((ImDrawIdx)(base + 2));
                dl->PrimWriteIdx((ImDrawIdx)(base + 0));
                dl->PrimWriteIdx((ImDrawIdx)(base + 2));
                dl->PrimWriteIdx((ImDrawIdx)(base + 3));
            }
        }
        #undef galaxy_vtx_col
    }

    if (performance_enabled(67)) dl->PopClipRect();

    // The catalog can distinguish the visible optical body from its full mesh extent.
    double vis_fraction = g->label_radius_fraction;

    double vis_xmin = 1e30, vis_xmax = -1e30, vis_ymin = 1e30, vis_ymax = -1e30;
    for (int s = 0; s < nseg; s++)
    {
        if (rim[s].x < -1e4 || rim[s].y < -1e4)
        {
            continue;
        }
        double vx = mid.x + (rim[s].x - mid.x) * vis_fraction;
        double vy = mid.y + (rim[s].y - mid.y) * vis_fraction;
        if (vx < vis_xmin)
        {
            vis_xmin = vx;
        }
        if (vx > vis_xmax)
        {
            vis_xmax = vx;
        }
        if (vy < vis_ymin)
        {
            vis_ymin = vy;
        }
        if (vy > vis_ymax)
        {
            vis_ymax = vy;
        }
    }

    if (vis_xmax > vis_xmin && vis_ymax > vis_ymin)
    {
        cel->drawnxmin = vis_xmin;
        cel->drawnxmax = vis_xmax;
        cel->drawnymin = vis_ymin;
        cel->drawnymax = vis_ymax;
    }
    else
    {
        cel->drawnxmin = xmin;
        cel->drawnxmax = xmax;
        cel->drawnymin = ymin;
        cel->drawnymax = ymax;
    }
    cel->onscreen = true;
    double drawn_h = (cel->drawnymax > cel->drawny) ? (cel->drawnymax - cel->drawny) : ((cel->drawnymax - cel->drawnymin) * 0.5);
    return fmax(1.0, drawn_h);
}

// ---------------------------------------------------------------------------------------------
// Comets.
//
// There is no body here to draw. The nucleus is a few kilometers of dirty ice and is below a pixel
// from any distance a comet has ever been looked at from, and none of what is actually seen
// belongs to it: a coma a hundred thousand kilometers wide boiled off it by the sun, and a tail
// blown out of that coma by the solar wind and by sunlight. So a comet is drawn as what it looks
// like -- a fuzzy ball with a streamer off it -- and never goes near draw_sphere().
//
// Two things follow from the tail being blown rather than dragged, and both of them show. It
// points away from the SUN and not backwards along the orbit, so an outbound comet flies
// tail-first. And its length is a distance in space rather than an angle in the sky, so it
// foreshortens: a comet seen from nearly along its own tail shows a stub, or a round halo with no
// tail at all. That is why everything below is built in space and projected point by point,
// instead of being drawn as a screen-space wedge off the head.

// How a comet's light is divided between the three things drawn from it. The condensation is the
// point path's business further down draw_single_object(), so what it gets is not passed to anything
// here -- it is simply what these two do not take.
static const double kComaShare = 0.45, kTailShare = 0.30;

static Point comet_cross(Point a, Point b)
{
    return Point(a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x);
}

// The same camera chain that fixes drawnx/drawny in compute_object_draw_coordinates(), for one
// point given relative to the viewer the way tmprel is -- so feeding it tmprel itself lands
// exactly on the head's drawn position, and the coma, the label, and the selection ring cannot
// disagree about where the comet is.
static bool comet_project(Point rel, const Rotation &viewer_plane, ImVec2 &out)
{
    Point p = rotate3D(rel, center, viewer_plane.v, -viewer_plane.a);
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();
    if (airy_rock) p = refract_true_point(p);
    Cartesian2D c(p, azimuth + azimuth_correction, altitude, zoom);
    if (c.x < -1e4 || c.y < -1e4) return false;                 // behind the camera
    out = ImVec2(dispcx + c.x * dispcx, dispcy + c.y * dispcx);
    return true;
}

// One vertex color of the coma or the tail: an emission tint carried at some surface brightness.
// A comet is not a blackbody and has no business being colored from one -- the green of a coma is
// C2 fluorescing in sunlight and the blue of an ion tail is CO+ doing the same -- so the tint is
// fixed and only its brightness varies. Put through black_to_transparent() so a dim value comes
// out as a faint wash of the full color rather than as a muddy dark one, and so it composites over
// a white background as well as over a black one; that is the road the point path's bloom circles
// take too.
static ImU32 comet_vtx(int r, int g, int b, double value)
{
    if (!(value > (1.0/255.0))) return IM_COL32(r, g, b, 0);
    if (value > 1.0) value = 1.0;

    // Whatever gets near the top of the scale comes out white, in an eye as on a plate: the tint
    // is what colors the faint parts, and the blazing middle of a coma is white in every
    // photograph ever taken of one. Left out, the core is a flat lime disc with a hard edge, which
    // is the one thing a coma never looks like.
    const double kWhiten = 0.5;
    if (value > kWhiten)
    {
        double w = (value - kWhiten) / (1.0 - kWhiten);
        r += (int)((255 - r) * w);
        g += (int)((255 - g) * w);
        b += (int)((255 - b) * w);
    }

    return Color::black_to_transparent(
        IM_COL32((int)(r*value), (int)(g*value), (int)(b*value), 255));
}

// Surface brightness down the axis of the tail, t running from the head to the tip. Steep, and it
// has to be: what a tail actually looks like is a blaze coming out of the coma that is half gone
// within a tenth of its length and a faint streamer for the rest, and a profile gentle enough to
// still be worth something at the far end reads as a searchlight beam instead. The divisor does
// that near work and the power closes the tail off at its end.
static double comet_tail_axial(double t)
{
    return pow(1.0 - t, 1.2) / (1.0 + t/0.12);
}

// Along the tail the color walks from the near-white green it leaves the coma with into the blue
// of the ion tail proper, t running from the head to the tip.
static ImU32 comet_tail_vtx(double t, double value)
{
    return comet_vtx((int)(152 - 47*t), (int)(212 - 72*t), (int)(246 + 9*t), value);
}

// Draws the coma and the tail, and returns the coma's radius on screen in pixels -- or zero if
// this comet has no coma worth drawing, in which case the caller falls back to the plain point
// path. The head itself is left to that path in either case: the condensation at the middle of a
// coma is a point source, and the code that draws point sources already draws it correctly.
static double draw_comet(CelestialObject *cel, double appmag)
{
    Comet *cm = (Comet*)cel;
    CelestialObject *light = cel->get_light_center();
    if (!light) return 0;

    double dist_m = cel->tmprel.magnitude();
    if (!(dist_m > 0)) return 0;

    double r_AU = cel->location.distance_to(light->location) * invAU;
    if (r_AU < 0.01) r_AU = 0.01;

    // Nothing is boiling off out at Jupiter. Water ice starts to sublimate in earnest around three
    // AU and is the whole show inside it; further out only the more volatile ices do anything at
    // all, and by five the comet is a bare rock with a magnitude and no picture. Faded rather than
    // switched, so that a comet does not sprout a tail between one frame and the next.
    const double kActivityFull = 3.0, kActivityNone = 5.0;
    double activity = (kActivityNone - r_AU) / (kActivityNone - kActivityFull);
    if (activity <= 0) return 0;
    if (activity > 1) activity = 1;

    double h, slope_r, slope_d;
    cm->light_curve_parameters(h, slope_r, slope_d);

    // How big a comet this is. No catalog states a coma diameter or a tail length, so both are
    // inferred from the one number that does say how much gas the thing is throwing off: the
    // absolute magnitude of its total light curve, referred here to H1 = 8, an unremarkable comet.
    // The tenth-power exponent is gentle on purpose. H1 runs across some fourteen magnitudes in
    // the catalog, and the straight 10^(0.2 dH) that the magnitudes themselves are built on would
    // hand Hale-Bopp a tail several AU long.
    double scale = pow(10.0, 0.1 * (8.0 - h));
    if (scale < 0.2) scale = 0.2;
    if (scale > 10.0) scale = 10.0;

    // A hundred thousand kilometers of coma and a tenth of an AU of tail for that unremarkable
    // comet at one AU, both growing as it comes in. Those are the middle of the observed ranges --
    // comas run from a few thousand kilometers to something over a million, tails from nothing to
    // about an AU, which is where the clamps sit. Against the three comets in the catalog anyone
    // has seen: Hyakutake's coma comes out a degree and a half across for the week it hung over
    // the Plough, Halley gets three tenths of an AU of tail and Hale-Bopp a quarter, all of which
    // is the right size for what was photographed.
    //
    // How fast they grow on the way in is the other thing the light curve knows. R1 is the slope
    // that separates a comet from a rock -- ten of it means the brightness going as the fourth
    // power of the solar distance -- and what is steepening is the outgassing, so the tail follows
    // it rather than a made-up exponent of its own. Clamped either side because a few hundred
    // rows of the catalog carry slopes that no comet has ever obeyed.
    double ramp = slope_r / 10.0;
    if (ramp < 0.4) ramp = 0.4;
    if (ramp > 2.0) ramp = 2.0;

    double coma_m = 1.0e8 * scale * pow(r_AU, -0.5);
    if (coma_m > 1.5e9) coma_m = 1.5e9;
    double tail_m = 1.5e10 * scale * pow(r_AU, -ramp);
    if (tail_m > 1.5 * AU) tail_m = 1.5 * AU;
    if (tail_m < coma_m * 4) tail_m = coma_m * 4;
    coma_m *= activity;
    tail_m *= activity;

    double coma_px = fabs(std::atan2(coma_m, dist_m)) * zoom * dispcx;
    if (!(coma_px >= 1.2)) return 0;                    // smaller than the bloom that would surround it: leave this one to the point path

    // Flux, in the units draw_galaxy() works in and for the same reason it does: the zoom squared
    // is what keeps an extended object's surface brightness the same as the view is magnified,
    // where a point source's bloom rightly stays the size it was. Divided by an area in pixels it
    // gives a pixel value, 255 being full.
    double total = pow(magnbase, -appmag) * global_brightness * zoom * zoom * 1e+4;
    if (!(total > 0)) return 0;

    Rotation viewer_plane = align_points_3d(to_viewer_plane(yaxis), yaxis, center);
    ImVec2 head;
    if (!comet_project(cel->tmprel, viewer_plane, head)) return 0;

    // The tail points away from the sun, and that is the whole of it: the gas is pushed out by the
    // solar wind and the dust by the pressure of sunlight, and neither has anything to do with
    // which way the comet happens to be travelling.
    Point antisun = cel->tmprel - light->tmprel;
    if (!(antisun.squared_magnitude() > 0)) return 0;
    antisun.scale(1);

    // The dust half of it does lag, though. A grain leaves the nucleus carrying the comet's own
    // orbital velocity and keeps it, so the further back down the tail it is, the further behind
    // the comet's present line of flight it has fallen -- and that is what curves a comet's tail,
    // growing as the square of the distance back. Only the part of the lag lying across the tail
    // is worth anything here; the part along it would just make the tail longer. Nothing stores a
    // velocity, so it is read off the orbit six hours either side of now and the comet put back,
    // the same trick the orbit tracer in draw_objects() uses.
    const double kBend = 0.22;
    Point lag;
    bool bent = false;
    if (cel->orbit && cel->orbit->center)
    {
        CelestialLocation was = cel->location;
        cm->update_location(simnow - 6 * 3600.0);
        CelestialLocation before = cel->location - here;
        cm->update_location(simnow + 6 * 3600.0);
        CelestialLocation after = cel->location - here;
        cel->location = was;

        Point v = Point(after) - Point(before);
        double along = v.x*antisun.x + v.y*antisun.y + v.z*antisun.z;
        Point across(antisun.x*along - v.x, antisun.y*along - v.y, antisun.z*along - v.z);
        if (across.squared_magnitude() > 0)
        {
            across.scale(1);
            lag = across;
            bent = true;
        }
    }

    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    double dispw = dispcx*2, disph = dispcy*2;

    // Surface brightness of the coma goes as one over the distance from the nucleus, which is not
    // a fudge: gas leaving the nucleus at a steady rate in every direction thins as the square of
    // the radius, and the column an observer looks down is longer towards the middle in exactly
    // the same proportion, so the two conspire and leave 1/rho. It is why a coma has a blazing
    // middle and no edge to speak of. Softened at both ends -- kCore keeps the singularity at the
    // origin from running away, where the condensation the point path draws is sitting anyway, and
    // the exponential is the molecules being broken up by sunlight faster than they can get any
    // further out, which is what really ends a coma. The 0.824 is what x/(x + kCore) e^-x
    // integrates to over the disc, and is there so the profile adds up to the coma's share.
    const double kCore = 0.08;
    double k_bright = total * kComaShare / (2.0 * _pi * 0.824 * coma_px);

    // How much of that is worth drawing, and the answer is not "the coma": a coma has no edge, and
    // what an observer sees the size of is however much of it stands above the faintest thing the
    // eye or the plate can pick out. So a bright comet shows a big coma and a faint one a small
    // coma out of the very same cloud, which is exactly what the records of any one comet across
    // an apparition show. Solving (x + kCore) e^x = k/(R*floor) for where the profile crosses that
    // floor, by Newton from a guess of one coma radius; it converges in a few passes across the
    // whole range of brightnesses in play here.
    const double kFloor = 1.5 / 255.0;
    double spread = 1.0;
    {
        double A = k_bright / (coma_px * kFloor);
        for (int it = 0; it < 12; it++)
        {
            double e = exp(spread);
            double f = (spread + kCore) * e - A;
            double step = f / ((spread + kCore + 1.0) * e);
            spread -= step;
            if (spread < 0.15) { spread = 0.15; break; }
            if (fabs(step) < 1e-4) break;
        }
        if (!(spread > 1.0)) spread = 1.0;              // never smaller than the coma itself, NaN included
        if (spread > 5.0) spread = 5.0;
    }
    double draw_px = coma_px * spread;

    // The tail comes out of the coma at the width of the coma it is coming out of, so it is sized
    // from what is actually visible of that rather than from the nominal radius underneath it.
    double coma_seen_m = coma_m * spread;

    // ---------------------------------------------------------------------------------- the tail
    const int kTailSeg = 40;                            // steps down the spine
    const int kTailLane = 7;                            // lanes across it, edge to edge through the axis
    ImVec2 spine[kTailSeg+1], ofs_u[kTailSeg+1], ofs_v[kTailSeg+1], nrm[kTailSeg+1];
    float half[kTailSeg+1];
    int last = -1;

    {
        // Two directions across the tail's axis, to measure its thickness with. Which two does not
        // matter; what they are for is projecting a real width in space, so that a tail pointed at
        // the viewer opens out into a fan instead of collapsing onto a line.
        Point u = comet_cross(antisun, xaxis);
        if (!(u.squared_magnitude() > 1e-6)) u = comet_cross(antisun, yaxis);
        u.scale(1);
        Point v = comet_cross(antisun, u);
        v.scale(1);

        for (int k = 0; k <= kTailSeg; k++)
        {
            double t = (double)k / kTailSeg;
            Point sp = cel->tmprel + antisun * (tail_m * t);
            if (bent) sp += lag * (tail_m * kBend * t * t);

            // sp is in viewer-relative coordinates, so its own magnitude is its distance from the
            // camera -- and a tail up to 1.5 AU long can run straight through that distance when
            // the comet itself is much closer than that, which happens: Earth passed within 0.1 AU
            // of Hyakutake days either side of the date this code is tested against, well inside
            // the length of the tail this loop was drawing it. Nothing at that range projects
            // sanely -- the perspective divide the Cartesian2D constructor does is blowing up
            // toward the camera plane, and comet_project()'s "behind camera" guard only catches
            // pt.z actually negative, not the near-zero positive values just before it, so a run of
            // samples on the approach can land at wildly wrong but still finite screen coordinates,
            // each too close to its neighbor to trip the jump check below, folding the ribbon back
            // on itself into a solid wedge instead of a break in the line. There is nothing
            // meaningful to draw that close in anyway -- the true sky there is full of tail in
            // every direction, not a thin ribbon a screen quad can stand in for -- so stop short of
            // the region where the projection degenerates rather than pushing a sample into it.
            if (sp.squared_magnitude() < dist_m*dist_m*0.01) break;

            ImVec2 sc, pu, pv;
            if (!comet_project(sp, viewer_plane, sc)) break;
            if (sc.x < -8*dispw || sc.x > 9*dispw || sc.y < -8*disph || sc.y > 9*disph) break;
            // vm_skymap is a whole sky flattened onto a rectangle, and a tail running off one edge
            // of it reappears at the other. Stop at the seam rather than drawing a band across the
            // entire map to get there.
            if (k && distance(sc, spine[k-1]) > dispw) break;

            double w_m = coma_seen_m * (0.55 + 2.0 * t);
            if (!comet_project(sp + u * w_m, viewer_plane, pu)) break;
            if (!comet_project(sp + v * w_m, viewer_plane, pv)) break;

            spine[k] = sc;
            ofs_u[k] = ImVec2(pu.x - sc.x, pu.y - sc.y);
            ofs_v[k] = ImVec2(pv.x - sc.x, pv.y - sc.y);
            last = k;
        }
    }

    if (last >= 2)
    {
        // Half-width of the tail at each sample, measured across whichever way the spine is
        // running on screen there. The tail's cross-section is a circle in space, so on screen it
        // is an ellipse whose axes are the two projected offsets worked out above, and an
        // ellipse's reach in a given direction is the root of the sum of the squares of its axes'
        // components along it.
        for (int k = 0; k <= last; k++)
        {
            ImVec2 a = spine[k > 0 ? k-1 : 0], b = spine[k < last ? k+1 : last];
            double dx = b.x - a.x, dy = b.y - a.y, dl2 = sqrt(dx*dx + dy*dy);
            nrm[k] = (dl2 > 1e-6) ? ImVec2(-dy/dl2, dx/dl2) : ImVec2(0, 1);
            double cu = ofs_u[k].x*nrm[k].x + ofs_u[k].y*nrm[k].y;
            double cv = ofs_v[k].x*nrm[k].x + ofs_v[k].y*nrm[k].y;
            half[k] = (float)fmax(0.8, sqrt(cu*cu + cv*cv));
        }

        // Across the tail: a rounded profile rather than a slab, since what is being looked
        // through is a cone of thin gas and there is far more of it to look through down the
        // middle than at the edge. Seven lanes, because five left the edges looking cut.
        static const double lane_at[kTailLane]  = { -1.0, -0.62, -0.3, 0.0, 0.3, 0.62, 1.0 };
        static const double lane_val[kTailLane] = {  0.0,  0.28,  0.72, 1.0, 0.72, 0.28, 0.0 };

        // Spread the tail's share of the comet's light over exactly what is about to be drawn,
        // summed rather than integrated because the projection can do anything it likes to the
        // spacing of the samples. That lane profile comes to about 0.94 half-widths integrated
        // across the tail; the rest of each term is the length of that step of spine.
        double sum = 0;
        for (int k = 0; k < last; k++)
            sum += comet_tail_axial((double)k/kTailSeg) * half[k] * 0.94 * distance(spine[k], spine[k+1]);
        double amp = (sum > 0) ? (total * kTailShare / sum) : 0;

        if (amp > 0)
        {
            dl->PrimReserve(last*(kTailLane-1)*6, last*(kTailLane-1)*4);
            for (int k = 0; k < last; k++)
            {
                double t0 = (double)k / kTailSeg, t1 = (double)(k+1) / kTailSeg;
                double a0 = amp * comet_tail_axial(t0), a1 = amp * comet_tail_axial(t1);
                for (int l = 0; l < kTailLane-1; l++)
                {
                    float o0 = half[k]   * (float)lane_at[l],   o1 = half[k+1] * (float)lane_at[l];
                    float p0 = half[k]   * (float)lane_at[l+1], p1 = half[k+1] * (float)lane_at[l+1];
                    unsigned int base = dl->_VtxCurrentIdx;
                    dl->PrimWriteVtx(ImVec2(spine[k  ].x + nrm[k  ].x*o0, spine[k  ].y + nrm[k  ].y*o0), uv, comet_tail_vtx(t0, a0*lane_val[l]));
                    dl->PrimWriteVtx(ImVec2(spine[k+1].x + nrm[k+1].x*o1, spine[k+1].y + nrm[k+1].y*o1), uv, comet_tail_vtx(t1, a1*lane_val[l]));
                    dl->PrimWriteVtx(ImVec2(spine[k+1].x + nrm[k+1].x*p1, spine[k+1].y + nrm[k+1].y*p1), uv, comet_tail_vtx(t1, a1*lane_val[l+1]));
                    dl->PrimWriteVtx(ImVec2(spine[k  ].x + nrm[k  ].x*p0, spine[k  ].y + nrm[k  ].y*p0), uv, comet_tail_vtx(t0, a0*lane_val[l+1]));
                    dl->PrimWriteIdx((ImDrawIdx)(base+0));
                    dl->PrimWriteIdx((ImDrawIdx)(base+1));
                    dl->PrimWriteIdx((ImDrawIdx)(base+2));
                    dl->PrimWriteIdx((ImDrawIdx)(base+0));
                    dl->PrimWriteIdx((ImDrawIdx)(base+2));
                    dl->PrimWriteIdx((ImDrawIdx)(base+3));
                }
            }
        }
    }

    // ---------------------------------------------------------------------------------- the coma
    const int kMaxComaSeg = 56;
    int nseg = (int)fmin((double)kMaxComaSeg, fmax(14.0, draw_px * 1.2));
    int nring = (int)fmin(18.0, fmax(5.0, draw_px * 0.45));

    // A coma is not quite round. The sunward side is pressed in against the outflow and the far
    // side is drawn out into the tail, so the whole thing is stretched a little the way the tail
    // goes -- the "hood" that makes a bright comet look like a paintbrush rather than a ball.
    const double kHood = 0.28;
    double hood_x = 0, hood_y = 0;
    if (last >= 1)
    {
        double dx = spine[1].x - spine[0].x, dy = spine[1].y - spine[0].y, dl2 = sqrt(dx*dx + dy*dy);
        if (dl2 > 1e-6) { hood_x = dx/dl2; hood_y = dy/dl2; }
    }

    ImVec2 rim[kMaxComaSeg];
    for (int s = 0; s < nseg; s++)
    {
        double t = s * (_pi * 2.0 / nseg), ct = cos(t), st = sin(t);
        double stretch = draw_px * (1.0 + kHood * (ct*hood_x + st*hood_y));
        rim[s] = ImVec2(head.x + ct*stretch, head.y + st*stretch);
    }

    #define coma_vtx_col(rho) comet_vtx(150, 255, 205, \
        k_bright * exp(-(double)(rho)/nring*spread) / (coma_px * ((double)(rho)/nring*spread + kCore)))

    dl->PrimReserve(nring*nseg*6, nring*nseg*4);
    for (int r = 0; r < nring; r++)
    {
        double f0 = (double)r / nring, f1 = (double)(r+1) / nring;
        for (int s = 0; s < nseg; s++)
        {
            int s1 = (s+1) % nseg;
            unsigned int base = dl->_VtxCurrentIdx;
            dl->PrimWriteVtx(ImVec2(head.x + (rim[s ].x - head.x)*f0, head.y + (rim[s ].y - head.y)*f0), uv, coma_vtx_col(r));
            dl->PrimWriteVtx(ImVec2(head.x + (rim[s1].x - head.x)*f0, head.y + (rim[s1].y - head.y)*f0), uv, coma_vtx_col(r));
            dl->PrimWriteVtx(ImVec2(head.x + (rim[s1].x - head.x)*f1, head.y + (rim[s1].y - head.y)*f1), uv, coma_vtx_col(r+1));
            dl->PrimWriteVtx(ImVec2(head.x + (rim[s ].x - head.x)*f1, head.y + (rim[s ].y - head.y)*f1), uv, coma_vtx_col(r+1));
            dl->PrimWriteIdx((ImDrawIdx)(base+0));
            dl->PrimWriteIdx((ImDrawIdx)(base+1));
            dl->PrimWriteIdx((ImDrawIdx)(base+2));
            dl->PrimWriteIdx((ImDrawIdx)(base+0));
            dl->PrimWriteIdx((ImDrawIdx)(base+2));
            dl->PrimWriteIdx((ImDrawIdx)(base+3));
        }
    }
    #undef coma_vtx_col

    // The coma is the part of a comet big enough to aim a mouse at, so it is what the picking in
    // inputs.cpp gets told about. The tail is deliberately left out of it: a box around a tail
    // forty degrees long would swallow half the sky and everything in it.
    cel->drawnxmin = head.x - draw_px; cel->drawnxmax = head.x + draw_px;
    cel->drawnymin = head.y - draw_px; cel->drawnymax = head.y + draw_px;
    cel->onscreen = true;
    return draw_px;
}

static bool satellite_marker_in_range(const CelestialObject* satellite)
{
    return view_mode == vm_model || !(satellite->tmprel.magnitude() > satellite->orbit->semimajor_axis * zoom * 6
        && angular_radius[satellite->seqno] < 0.01 * fiftyseventh);
}

class BrighterLabelNeighbors
{
public:
    struct StellarGroup
    {
        const CelestialObject* owner = nullptr;
        double magnitude = std::numeric_limits<double>::infinity();
        bool selected = false;
    };

private:
    struct Entry
    {
        double x, y, magnitude;
        const Star* stellar_identity;
    };
    std::unordered_map<uint64_t, std::vector<Entry>> cells;
    std::unordered_map<const Star*, StellarGroup> stellar_groups;

    static int cell_coordinate(double pixel)
    {
        return static_cast<int>(std::floor(pixel / object_label_separation));
    }

    static uint64_t cell_key(int x, int y)
    {
        return (uint64_t(uint32_t(x)) << 32) | uint32_t(y);
    }

public:
    static bool in_range(const CelestialObject* object)
    {
        const double margin = object_label_separation;
        return object->drawnx >= -margin && object->drawnx <= 2 * dispcx + margin
            && object->drawny >= -margin && object->drawny <= 2 * dispcy + margin;
    }

    void add(CelestialObject* object)
    {
        const double magnitude = vmag_cache[object->seqno];
        const Star* identity = object->typeclass() == class_star
            ? stellar_display_target(static_cast<Star*>(object)) : nullptr;
        if (identity && identity->multisys)
        {
            auto& group = stellar_groups[identity];
            // Prefer the primary's position when it is drawable. A visible companion
            // can carry the shared label if the primary was culled.
            if (!group.owner || identity == object) group.owner = object;
            group.magnitude = std::fmin(group.magnitude, magnitude);
            group.selected = group.selected || object->seqno == selected;
        }
        if (std::isnan(magnitude)) return;
        cells[cell_key(cell_coordinate(object->drawnx), cell_coordinate(object->drawny))]
            .push_back({object->drawnx, object->drawny, magnitude, identity});
    }

    const StellarGroup* stellar_group(const Star* identity) const
    {
        if (!identity || !identity->multisys) return nullptr;
        const auto group = stellar_groups.find(identity);
        return group == stellar_groups.end() ? nullptr : &group->second;
    }

    void sort_by_brightness()
    {
        for (auto& cell : cells)
        {
            auto& entries = cell.second;
            std::sort(entries.begin(), entries.end(),
                [](const Entry& a, const Entry& b) { return a.magnitude < b.magnitude; });
        }
    }

    bool has_brighter_neighbor(const CelestialObject* object, double magnitude, const Star* identity) const
    {
        if (cells.empty() || !in_range(object)) return false;
        const int x = cell_coordinate(object->drawnx);
        const int y = cell_coordinate(object->drawny);
        for (int row = y - 1; row <= y + 1; ++row)
        {
            for (int column = x - 1; column <= x + 1; ++column)
            {
                const auto cell = cells.find(cell_key(column, row));
                if (cell == cells.end()) continue;
                for (const Entry& entry : cell->second)
                {
                    if (!(entry.magnitude < magnitude)) break;
                    if (identity && entry.stellar_identity == identity) continue;
                    const double dx = entry.x - object->drawnx;
                    const double dy = entry.y - object->drawny;
                    if (dx * dx + dy * dy < object_label_separation * object_label_separation) return true;
                }
            }
        }
        return false;
    }
};

static constexpr double sky_map_min_disc_radius = .75;
static constexpr double sky_map_mesh_radius = 4;

static double sky_map_ring_angle(CelestialObject* object)
{
    const auto cls = object->typeclass();
    if (cls != class_planet && cls != class_moon) return 0;
    const double radius = static_cast<Planet*>(object)->ring_radius;
    if (!(radius > 0)) return 0;
    const double distance = object->tmprel.magnitude();
    return distance > radius ? std::asin(radius / distance) : half_pi;
}

static double object_bloom_radius(double magnitude)
{
    return fabs(pow(pow(magnbase, -magnitude), 0.5) * global_brightness);
}

static double object_flare_strength(double bloom_radius, double disc_radius)
{
    return fmin(max_flare, fmax(0, bloom_radius - max_bloomrad) * 15 / fmax(1, disc_radius));
}

static bool stellar_flare_reaches_viewport(int index)
{
    CelestialObject* star = cels[index];
    if (!projected_position_available(star->drawnx, star->drawny)) return false;
    double radius = angular_radius[index] * zoom * dispcx;
    if (view_mode == vm_skymap) radius /= _pi;
    const double strength = object_flare_strength(object_bloom_radius(vmag_cache[index] - sky_mag_shift), radius);
    return strength > 0 && flare_reaches_viewport(projected_flare_disc(star, radius), flare_base_length(strength));
}

static bool paint_single_object(int i, const BrighterLabelNeighbors* label_neighbors)
{
    if (exclude_observing_object(cels[i])) return false;
    cels[i]->label_shown = false;
    bool obj_is_localsys = (cels[i]->cenobj == mycenobj);
    if (!show_localsys && obj_is_localsys) return false;

    int j;
    double coma_px = 0;
    cel_obj_class cls = cels[i]->typeclass();
    const bool planetary = cls == class_planet || cls == class_moon;
    const bool sky_map = view_mode == vm_skymap;
    xycoord = ImVec2(cels[i]->drawnx, cels[i]->drawny);
    appmag = vmag_cache[i] - sky_mag_shift;
    bloomrad = object_bloom_radius(appmag);
    double f_ang = angular_radius[i]*zoom*dispcx;
    if (sky_map) f_ang /= _pi;
    const double ring_pixels = sky_map && planetary ? sky_map_ring_angle(cels[i]) * zoom * dispcx / _pi : 0;
    flare = object_flare_strength(bloomrad, f_ang);
    bool gasball = view_mode == vm_horizon && whereami > 0 && uses_gaseous_map(cels[whereami]->type);
    double cutoff_alt = gasball ? -25*fiftyseventh : 0;

    if (view_mode == vm_horizon && whereami >= 0 && cels[whereami])
    {
        CelestialObject *cel = cels[whereami];
        Planet *p;
        double horizon_lift_rad = 0;
        if ((cel->typeclass() == class_planet || cel->typeclass() == class_moon) && !uses_gaseous_map(cel->type))
        {
            p = (Planet*)cel;
            horizon_lift_rad = p->atmospheric_horizon_lift();

            double R = cel->get_equatorial_radius();
            if (R <= 0)
            {
                R = cel->volumetric_mean_radius;
            }
            double h_eye = fmax(0.01, viewer_eye_height);
            double horizon_dip_rad = (R > 0) ? acos(R / (R + h_eye)) : 0.0;
            double net_horizon_angle = horizon_lift_rad - horizon_dip_rad;

            cutoff_alt += net_horizon_angle;
        }
    }

    double atm_pressure = (whereami >= 0 && uses_rocky_map(cels[whereami]->type)) ? observer_pressure(static_cast<Planet*>(cels[whereami])) : 0;
    double atm_yellowing = 0;
    if (atm_pressure)
    {
        if (view_mode == vm_horizon)
        {
            double zenith_rad = find_3D_angle(cels[i]->viewrel, yaxis, center);
            atm_yellowing = Color::compute_atmospheric_yellowing(atm_pressure, zenith_rad);
        }
        else atm_yellowing = 0; // Color::compute_atmospheric_yellowing(atm_pressure, 0);
    }

    /*double f_bloom = (bloomrad>1.5*max_bloomrad) ? 1.0+sqrt(bloomrad-1.5*max_bloomrad)*13 : 0;
    double f_mag = fmax(0.0, -1.0 - vmag_cache[i]) * 20.0;
    flare = fmin(max_flare, fmax(f_bloom, f_mag) / fmax(1, f_ang));*/

    // if (flare >= 5) std::cout << cels[i]->name << " f_bloom=" << f_bloom << " f_mag=" << f_mag << " f_ang=" << f_ang << " flare=" << flare << std::endl;
    if (view_mode == vm_horizon && whereami >= 0 && !has_mapped_horizon(cels[whereami])
        && cels[i]->Decl_as_radians(here) < cutoff_alt - angular_radius[i]) flare = 0;
    bloomrad = fmin(max_bloomrad, bloomrad*10);
    if (cls == class_galaxy)
    {
        double r = draw_galaxy(cels[i], appmag);
        if (r > 0)
        {
            bloomrad_cache[i] = bloomrad = r;
            discinstead[i] = false;
            if (selected == i)
            {
                double sel_r = fmax(cels[i]->drawnxmax - cels[i]->drawnxmin, cels[i]->drawnymax - cels[i]->drawnymin) * 0.5 + 2;
                ImGui::GetBackgroundDrawList()->AddCircle(xycoord, sel_r,
                    global_style.selected_color, 0, 2);
            }
            goto labels_step;
        }
        // Too small, too faint, or off screen: fall through to the point path below.
        if (i != inside_galaxy_idx || view_mode == vm_model) goto dot_instead;
    }
    else if (cls == class_satellite)
    {
        if (!show_sats || !cels[i]->orbit || !cels[i]->orbit->center) return false;
        if (!satellite_marker_in_range(cels[i]))
        {
            cels[i]->drawnx = cels[i]->drawny = -1e9;
            return false;
        }

        const auto* light = cels[i]->get_light_center();
        const bool in_shadow = light && cels[i]->orbit->center->location.local_position.get_distance_to_line(
            cels[i]->location.local_position, light->location.local_position) < cels[i]->volumetric_mean_radius;

        ImU32 satcol = (i == selected)
            ? global_style.selected_color
            : (in_shadow
                ? IM_COL32(128,  96,  64, 255)
                : (whtbkgd
                    ? IM_COL32(  0,   0,   0, 255)
                    : IM_COL32(255, 255, 255, 255)));

        if (show_labels || lbl_localsys || show_consln || show_grid)
        {
            bloomrad_cache[i] = bloomrad = draw_satellite_icon(xycoord, satcol);
            if (cels[i]->onscreen && bloomrad > bigcel_sz)
            {
                biggest_cel = cels[i];
                bigcel_sz = bloomrad;
            }
        }
        else
        {
            ImGui::GetBackgroundDrawList()->AddCircleFilled(xycoord, 1, satcol);
            bloomrad_cache[i] = bloomrad = 1;
        }
        if (view_mode == vm_model) cels[i]->onscreen = true;
    }
    else if (cls == class_comet)
    {
        coma_px = draw_comet(cels[i], appmag);
        if (cels[i]->onscreen && coma_px > bigcel_sz)
        {
            biggest_cel = cels[i];
            bigcel_sz = coma_px;
        }
        if (coma_px > 0)
        {
            // What the coma and the tail did not take is the condensation at the head, and the
            // point path below draws it: it is a point source, and that code already knows how to
            // draw one. Handed over as a magnitude, since that is the currency it works in.
            appmag -= log(1.0 - kComaShare - kTailShare) * invlogmagnbase;
        }
        goto dot_instead;
    }
    else if (sky_map ? ((cls == class_star || planetary) && f_ang >= sky_map_min_disc_radius)
            || (cls == class_star && angular_radius[i]*zoom > sphere_rad_threshold)
            || ring_pixels > sky_map_mesh_radius
        : angular_radius[i]*zoom > sphere_rad_threshold
            || (planetary && ((Planet*)cels[i])->ring_radius > cels[i]->get_equatorial_radius()))
    {
        // An eclipsed star loses its glare along with its light: the flare drawn here is the
        // scatter of an overwhelming photosphere in the eye and in the air, and as the moon
        // covers that photosphere it goes with it. What is left behind, and only then, is the
        // corona -- a million times fainter, and invisible any other day of the century.
        double obsc = (cels[i] == eclipsed_light) ? eclipsed_fraction : 0.0;
        if (flare)
        {
            Color col = cls == class_star
                ? Color::color_from_star(appmag, (Star*)cels[i], cels[i]->BV_color + atm_yellowing)
                : Color::color_from_planet(appmag, cels[i], planet_bv_correction + atm_yellowing);
            draw_flare(flare * (1.0 - obsc), col, vmag_cache[i], projected_flare_disc(cels[i], f_ang));
        }
        if (obsc > 0) draw_corona(xycoord, f_ang, obsc, cels[i]->BV_color);

        CelestialObject *cel = cels[i];
        if (sky_map && std::max(f_ang, ring_pixels) <= sky_map_mesh_radius)
        {
            // A single disc covers a small projected body smoothly.
            bloomrad = std::max(0.9, f_ang);
            const Color color = cls == class_star
                ? Color::color_from_star(4.2, static_cast<Star*>(cel), cel->BV_color)
                : Color::color_from_planet(appmag, cel, planet_bv_correction);
            const RGB3 rgb = Color::rgb_from_color(color, -1);
            ImGui::GetBackgroundDrawList()->AddCircleFilled(xycoord, bloomrad,
                IM_COL32(rgb.r, rgb.g, rgb.b, 255));
            cel->drawnxmin = cel->drawnx - bloomrad;
            cel->drawnxmax = cel->drawnx + bloomrad;
            cel->drawnymin = cel->drawny - bloomrad;
            cel->drawnymax = cel->drawny + bloomrad;
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            cel->onscreen = cel->drawnxmax > 0 && cel->drawnxmin < display.x
                && cel->drawnymax > 0 && cel->drawnymin < display.y;
            bloomrad_cache[i] = bloomrad;
        }
        else bloomrad_cache[i] = bloomrad = draw_sphere(cel, angular_radius[i]*zoom);
        if (cels[i]->onscreen && bloomrad > bigcel_sz)
        {
            biggest_cel = cels[i];
            bigcel_sz = bloomrad;
        }
        discinstead[i] = false;
        if (!cels[1]) return false;
        if (view_mode == vm_model && !cel->onscreen) goto dot_instead;

        if (selected == i)
        {
            xycoord = ImVec2(cels[i]->drawnx, cels[i]->drawny);
            ImGui::GetBackgroundDrawList()->AddCircle(xycoord, bloomrad+2, global_style.selected_color, 0, 2);
        }
    }
    else
    {
        dot_instead:
        discinstead[i] = false;

        if (view_mode == vm_model) appmag = fmin(3, appmag-5);

        Color col = cls == class_star
            ? Color::color_from_star(appmag, (Star*)cels[i], cels[i]->BV_color + atm_yellowing,
                !mycenobj || !obj_is_localsys)
            : Color::color_from_planet(appmag, cels[i], planet_bv_correction + atm_yellowing);

        // Adjust for mesopic and scotopic color perception, e.g. dim red stars tend to look grayish.
        float effmag = vmag_cache[i] + global_magshift + atm_yellowing;
        if (effmag > 2)
        {
            double effect = fmin(1, (effmag - 2) / 8), effect1 = 1.0 - effect;
            col.red = effect*0.5*col.green + effect1*col.red;
            col.blue = effect*col.green + effect1*col.blue;
        }

        if (flare)
        {
            const bool has_disc = cls == class_star || cls == class_planet || cls == class_moon;
            const FlareDisc disc = has_disc ? projected_flare_disc(cels[i], f_ang) : FlareDisc{xycoord, 0};
            draw_flare(flare, col, vmag_cache[i], disc);
            double f3 = flare / 3;
            if (cels[i]->onscreen && f3 > bigcel_sz)
            {
                biggest_cel = cels[i];
                bigcel_sz = f3;
            }
        }

        const double point_brightness = view_mode == vm_model ? fmax(1, global_brightness) : global_brightness;
        double brght = pow(magnbase, -appmag) * point_brightness * 50;
        double circ, lbrght, lpxval, tosub, softmod = 1.0 - bloom_softness;
        // if (i == 1075) std::cout << i << ":" << cels[i]->name << ": " << brght << std::endl;
        bool first = true;
        std::vector<double> circradii, circpixvals;
        for (bloomrad = 0.5; brght > 0; bloomrad += 0.5)
        {
            if (first)
            {
                double area = _pi * bloomrad * bloomrad;
                lbrght = brght*softmod;
                lpxval = lbrght/area;
                tosub = fmin(area, lbrght);
                circradii.push_back(bloomrad);
                circpixvals.push_back(fmin(1, lpxval));
                // if (i == 1075) std::cout << " area " << area << " so " << brght << " - " << tosub << " = ";
                brght -= tosub;
                // if (i == 1075) std::cout << brght << std::endl;
                first = false;
            }
            else
            {
                circ = 2.0 * _pi * bloomrad;
                lbrght = brght*softmod;
                lpxval = lbrght/circ;
                tosub = fmin(circ, lbrght);
                circradii.push_back(bloomrad);
                circpixvals.push_back(fmin(1, lpxval));
                // if (i == 1075) std::cout << " circ " << circ << " so " << brght << " - " << tosub << " = ";
                brght -= tosub;
                // if (i == 1075) std::cout << brght << std::endl;
            }
            if (bloomrad >= max_bloomrad) break;
            if (lpxval < 0.03) break;
        }
        bloomrad_cache[i] = fmin(1.414, bloomrad);

        double divisor = 1.0 / fmax(.00392, fmin(col.red, col.blue));
        col.red *= divisor; col.green *= divisor; col.blue *= divisor;
        int n = circradii.size();
        // if (i == 1075) std::cout << n << " radii:" << std::endl;
        for (j=n-1; j>=0; j--)
        {
            jay = circradii[j];
            RGB3 rgb = Color::rgb_from_color(col, circpixvals[j]);
            // if (i == 1075) std::cout << " draw radius " << jay << " pixel value * " << circpixvals[j] << std::endl;
            if (rgb.r >= 8 || rgb.b >= 8)
            {
                ImGui::GetBackgroundDrawList()->AddCircleFilled(xycoord, fmax(0.9, jay),
                    Color::black_to_transparent(IM_COL32(rgb.r, rgb.g, rgb.b, 255)), 0);
                cels[i]->onscreen = true;
            }
            if (rgb.r == 255 && rgb.b == 255) break;
        }
    }

    // A comet drawn as a comet is far larger than the condensation the point path just finished
    // with, and the label and the selection ring belong outside the coma rather than buried in it.
    // The cache goes with it so the layering in draw_objects() puts a comet in front of the field
    // stars it is drifting over, and not behind them.
    if (coma_px > bloomrad)
    {
        bloomrad = coma_px;
        bloomrad_cache[i] = coma_px;
    }
    if (selected == i && cels[1])
    {
        xycoord = ImVec2(cels[i]->drawnx, cels[i]->drawny);
        ImGui::GetBackgroundDrawList()->AddCircle(xycoord, bloomrad+2, global_style.selected_color, 0, 2);
    }


    labels_step:
    if (view_mode == vm_model && !cels[i]->onscreen && i != selected) return true;
    Star *s = cls == class_star ? static_cast<Star*>(cels[i]) : nullptr;
    Star *label_star = stellar_display_target(s);
    const auto* group = label_neighbors ? label_neighbors->stellar_group(label_star) : nullptr;
    if (group && group->owner != cels[i]) return true;
    const double label_magnitude = group ? group->magnitude : vmag_cache[i];
    const bool label_selected = i == selected || (group && group->selected);
    const bool resolved_companion = s && label_star == s && s->get_component() > 'A';
    bool add_label = view_mode == vm_model && lbl_localsys && cls != class_star;
    if ( (show_labels && s && (!cels[i]->orbit || resolved_companion || (group && label_star != s)) &&
            ((!cbolbls_selected_idx && label_magnitude - sky_mag_shift <= appmagn_lblcut)
            || (cbolbls_selected_idx == lbltype_intrinsic && cels[i]->absolute_magnitude <= absmagn_lblcut)
            || (cbolbls_selected_idx == lbltype_nearby && here.distance_to(cels[i]->location) <= distance_lblcut)
            || (cbolbls_selected_idx == lbltype_Bayer && strlen(s->Bayer) && (!cons4lbl || s->matches_constellation(cons4lbl->abbrev.c_str())))
            || (cbolbls_selected_idx == lbltype_Flamsteed && strlen(s->Flamsteed) && (!cons4lbl || s->matches_constellation(cons4lbl->abbrev.c_str())))
            || ((cbolbls_selected_idx == lbltype_Gould && s->GouldNo > 0) && (!cons4lbl || s->matches_constellation(cons4lbl->abbrev.c_str())))
            || (cbolbls_selected_idx == lbltype_sunlike && s->is_sunlike())
            || (cbolbls_selected_idx == lbltype_planets && (s->get_planet_count() >= planets_lblcut) )
            || (cbolbls_selected_idx == lbltype_planethz && (s->get_hz_planet_count()) )
            || (cbolbls_selected_idx == lbltype_binary && (s->multisys))
            || (cbolbls_selected_idx == lbltype_knpole && cels[i]->known_poles)
            ))
        || (obj_is_localsys && lbl_localsys
            && ((cels[i]->mass >= lmasslim)
                || (vmag_cache[i] < (mag_limit_adjusted-4))
                || (cels[i]->tmprel.magnitude() < AU)
                )
            )
        || (cels[i]->type == galaxy && label_galaxies
            && ((vmag_cache[i] < mag_limit_adjusted)
                || ((vmag_cache[i] < (mag_limit_adjusted + 1.3)) && angular_radius[i] >= 0.1 * fiftyseventh)
               )
           )
        || label_selected)
        add_label = true;

    if (!add_label && label_favestars && s)
        if (s->is_faved) add_label = true;

    if (add_label && !moon_label_separated(cels[i])) add_label = false;

    if (add_label && (!label_neighbors || !label_neighbors->has_brighter_neighbor(cels[i], label_magnitude, label_star)))
    {
        const char *dispname = label_star ? label_star->name : cels[i]->name;
        int l = strlen(dispname);
        if (!l) return true;
        int disph = dispcy * 2;
        std::string lopped;
        bool resolved_system = resolved_companion;
        if (label_star && label_star->multisys)
        {
            for (char slot = 'A'; slot <= 'Z' && !resolved_system; ++slot)
            {
                Star* member = label_star->multisys->get_member(slot);
                if (member && !member->deleted && stellar_display_target(member) != label_star) resolved_system = true;
            }
        }
        if (dispname[l-1] == 'A' && cels[i] != mycenobj && !resolved_system)
        {
            lopped = lop_component(dispname);
            dispname = lopped.c_str();
        }
        ImFont *font = global_font;
        std::string str;
        cel_obj_class cls = cels[i]->typeclass();
        double lfontsz = global_font_size;

        if (cls == class_planet)
        {
            if (dispname[l-2] == ' ')
            {
                if (l>4 && dispname[l-4] == ' ')
                    dispname = &dispname[l-3];
                else dispname = &dispname[l-1];
            }
            else if (l>4 && dispname[l-3] == ' ')
            {
                if (dispname[l-2] >= 'A' && dispname[l-2] <= 'Z' && dispname[l-1] >= 'b' && dispname[l-2] <= 'z')
                    dispname = &dispname[l-2];
            }
        }
        else if (cls == class_star)
        {
            bool distinct_designation = false;
            if (resolved_companion && label_star->multisys)
            {
                const auto designation = [&](Star *member)
                {
                    if (cbolbls_selected_idx == lbltype_Bayer && member->BayerGrkno >= 0)
                        return squeeze_spaces(member->Bayer);
                    if (cbolbls_selected_idx == lbltype_Flamsteed)
                        return squeeze_spaces(member->Flamsteed);
                    if (cbolbls_selected_idx == lbltype_Gould && member->GouldNo > 0)
                        return std::to_string(member->GouldNo) + ":" + member->Gouldcons;
                    return std::string();
                };
                const std::string own = designation(label_star);
                distinct_designation = !own.empty();
                for (char slot = 'A'; slot <= 'Z' && distinct_designation; ++slot)
                {
                    Star *member = label_star->multisys->get_member(slot);
                    if (member && member != label_star && !member->deleted && designation(member) == own)
                        distinct_designation = false;
                }
            }
            if (resolved_companion && !distinct_designation)
            {
                // Shared catalog identifiers must not erase a resolved component's published label.
                if (obj_is_localsys && label_star->local_name.size()) dispname = label_star->local_name.c_str();
            }
            else if (cbolbls_selected_idx == lbltype_Bayer && label_star->BayerGrkno >= 0)
            {
                // str = trim(std::string(((Star*)cels[i])->Bayer).substr(0, strlen(((Star*)cels[i])->Bayer)-3));
                // dispname = str.c_str();
                int lBayerGrkNo = label_star->BayerGrkno;
                if (lBayerGrkNo >= 100) lBayerGrkNo = (lBayerGrkNo-100)/10;
                char c = Greek_symbol_mapping[lBayerGrkNo];
                str = std::string(1, c);
                if (label_star->Bayer[3] >= '1') str += std::string(1, label_star->Bayer[3]);
                dispname = str.c_str();
                font = Greek_font;
                lfontsz *= 1.312;           // for better visibility
            }
            else if (cbolbls_selected_idx == lbltype_Flamsteed && strlen(label_star->Flamsteed))
            {
                str = trim(std::string(label_star->Flamsteed).substr(0, strlen(label_star->Flamsteed)-3));
                dispname = str.c_str();
            }
            else if (cbolbls_selected_idx == lbltype_Gould && label_star->GouldNo > 0)
            {
                str = std::to_string(label_star->GouldNo);
                dispname = str.c_str();
            }
            else if (obj_is_localsys && label_star->local_name.size())
                dispname = label_star->local_name.c_str();
            else if (shortnames)
            {
                Star *s = label_star;
                if (strlen(s->Bayer)) str = squeeze_spaces(s->Bayer);
                else if (strlen(s->Flamsteed)) str = squeeze_spaces(s->Flamsteed);
                else if (s->GouldNo > 0) str = std::to_string(s->GouldNo) + std::string("G ") + std::string(s->Gouldcons);
                else str = dispname;
                dispname = str.c_str();
            }
        }
        else if (cls == class_galaxy && i == inside_galaxy_idx)
        {
            dispname = "Galactic Center";
        }

        ImVec2 sz = ImGui::CalcTextSize(dispname);
        int dy = (cls == class_galaxy && cels[i]->drawnymax > cels[i]->drawny)
            ? (cels[i]->drawnymax + 1)
            : (cels[i]->drawny + bloomrad + 1);
        if (cels[i]->drawny < disph && dy > disph-sz.y)
        {
            dy = disph-sz.y;
        }

        #if cache_labels
        if (view_mode != vm_horizon || cels[i]->viewrel.y >= 0)
        {
            DrawLabel llbl;
            llbl.font = font;
            llbl.fontsz = lfontsz;
            llbl.pos = ImVec2(cels[i]->drawnx - sz.x/2, dy);
            llbl.color = Color::ensure_wcag_contrast(
                    label_selected ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true);
            llbl.text = dispname;
            labels2draw.push_back(llbl);
        }
        #else
        ImGui::GetBackgroundDrawList()->AddText(font, lfontsz, ImVec2(cels[i]->drawnx - sz.x/2, dy),
            Color::ensure_wcag_contrast(
                label_selected ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true),
            dispname);
        #endif
        cels[i]->label_shown = true;
    }
    return true;
}

bool draw_single_object(int i)
{
    return paint_single_object(i, nullptr);
}

void draw_galaxy_band()
{
    if (!show_galaxy_band || inside_galaxy_idx < 0)
    {
        return;
    }
    if (view_mode == vm_system || view_mode == vm_model)
    {
        return;
    }

    CelestialObject *cel = cels[inside_galaxy_idx];
    if (exclude_observing_object(cel)) return;
    Galaxy *g = (Galaxy*)cel;
    if (g->tmprel.magnitude() > g->volumetric_mean_radius)
    {
        return;
    }
    bool airy_rock = (view_mode == vm_horizon) && (whereami > 0) && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    Rotation pl = g->location.local_system_plane;
    Point viewer_dir = rotate3D(g->tmprel, center, pl.v, pl.a);
    double gyaw = find_angle_along_vector(zaxis, viewer_dir, center, yaxis);

    double sky_factor = (view_mode == vm_horizon) ? pow(magnbase, sky_mag_shift) : 1.0;
    if (sky_factor < 0.005)
    {
        return;
    }

    GLuint tex_id = gputex_galaxy_internal(cel->name, whtbkgd);
    if (!tex_id)
    {
        return;
    }

    const int N_lon = 240;
    const int N_lat = 24;

    struct BandVertex
    {
        ImVec2 pos;
        ImVec2 uv;
        ImU32 col;
        bool valid;
    };

    static FrameScratch<BandVertex> band_grid;
    std::vector<BandVertex> local_grid;
    auto& grid = frame_scratch_enabled() ? band_grid.acquire(inside_galaxy_idx, dispcx * 2, dispcy * 2) : local_grid;
    grid.resize((N_lon + 1) * (N_lat + 1));

    double az = azimuth + azimuth_correction;
    double alt = altitude;

    float bg_mult = global_brightness * 0.25f;

    bg_mult = fmin(1.0, pow(bg_mult, global_inverse_gamma));

    double invrootzoom = 1.0 / sqrt(zoom);
    for (int j = 0; j <= N_lat; j++)
    {
        float v = (float)j / (float)N_lat;
        double lat = (0.5 - (double)v) * (_pi / 3.0); // +pi/6 at j=0 down to -pi/6 at j=N_lat

        double lat_deg = fabs(lat) * fiftyseven;
        double edge_fade = 1.0;
        if (lat_deg > 22.5)
        {
            double t = (30.0 - lat_deg) / 7.5;
            if (t < 0.0)
            {
                t = 0.0;
            }
            edge_fade = t * t * (3.0 - 2.0 * t);
        }

        int alpha = (int)(255.0 * edge_fade * sky_factor * std::min(1.0, bg_mult * invrootzoom ));
        if (alpha < 0)
        {
            alpha = 0;
        }
        if (alpha > 255)
        {
            alpha = 255;
        }
        ImU32 vcol = IM_COL32(255, 255, 255, alpha);

        for (int i = 0; i <= N_lon; i++)
        {
            float u = (float)i / (float)N_lon;
            double lon = ((double)u - 0.5) * (2.0 * _pi); // -pi at i=0 to +pi at i=N_lon

            Point pt = Point::from_ra_dec(lon, lat, 1.0, 0);
            pt = rotate3D(pt, center, yaxis, gyaw);
            pt = rotate3D(pt, center, pl.v, -pl.a);
            pt = to_viewer_plane(pt, 1);
            if (airy_rock)
            {
                pt = refract_true_point(pt);
            }

            BandVertex& vtx = grid[j * (N_lon + 1) + i];
            vtx.uv = ImVec2(u, v);
            if (airy_rock)
            {
                double atm_pressure = observer_pressure(static_cast<Planet*>(cels[whereami]));
                double zenith_rad = find_3D_angle(pt, yaxis, center);
                double atm_yellowing = Color::compute_atmospheric_yellowing(atm_pressure, zenith_rad);
                Color ycol = Color::color_from_magnitude_indices(0, -bv_correction + atm_yellowing);
                RGB3 yrgb = Color::rgb_from_color(ycol, -1);
                vtx.col = IM_COL32(yrgb.r, yrgb.g, yrgb.b, alpha);
            }
            else
            {
                vtx.col = vcol;
            }

            if (view_mode == vm_skymap)
            {
                Cartesian2D cart(pt, az, alt, zoom);
                vtx.pos.x = (float)(dispcx + dispcx * cart.x);
                vtx.pos.y = (float)(dispcy + dispcx * cart.y);
                vtx.valid = true;
            }
            else
            {
                Point vp = pt;
                if (az)
                {
                    vp = rotate3D(vp, center, yaxis, -az);
                }
                if (alt)
                {
                    vp = rotate3D(vp, center, xaxis, alt);
                }

                if (vp.z > 0.02)
                {
                    vtx.pos.x = (float)(dispcx + dispcx * (vp.x / vp.z * zoom));
                    vtx.pos.y = (float)(dispcy + dispcx * (-vp.y / vp.z * zoom));
                    vtx.valid = true;
                }
                else
                {
                    vtx.pos.x = 0;
                    vtx.pos.y = 0;
                    vtx.valid = false;
                }
            }
        }
    }

    ImDrawList *list = ImGui::GetBackgroundDrawList();
    list->PushTexture((ImTextureID)(intptr_t)tex_id);

    float dispw = dispcx * 2.0f;
    float disph = dispcy * 2.0f;
    const float background_bottom = performance_enabled(67) ? horizon_background_clip_y() : disph;
    if (performance_enabled(67)) list->PushClipRect(ImVec2(0, 0), ImVec2(dispw, background_bottom), true);

    for (int j = 0; j < N_lat; j++)
    {
        for (int i = 0; i < N_lon; i++)
        {
            const BandVertex& v00 = grid[j * (N_lon + 1) + i];
            const BandVertex& v10 = grid[j * (N_lon + 1) + (i + 1)];
            const BandVertex& v11 = grid[(j + 1) * (N_lon + 1) + (i + 1)];
            const BandVertex& v01 = grid[(j + 1) * (N_lon + 1) + i];

            if (!v00.valid || !v10.valid || !v11.valid || !v01.valid)
            {
                continue;
            }

            if ((v00.col & IM_COL32_A_MASK) == 0 &&
                (v10.col & IM_COL32_A_MASK) == 0 &&
                (v11.col & IM_COL32_A_MASK) == 0 &&
                (v01.col & IM_COL32_A_MASK) == 0)
            {
                continue;
            }

            if (view_mode == vm_skymap)
            {
                float min_x = std::min({v00.pos.x, v10.pos.x, v11.pos.x, v01.pos.x});
                float max_x = std::max({v00.pos.x, v10.pos.x, v11.pos.x, v01.pos.x});
                float wrap_thresh = (float)(1.5 * dispcx * zoom);
                bool wrapped = (max_x - min_x) > wrap_thresh;
                if (wrapped)
                {
                    float wrap_w = (float)(2.0 * dispcx * zoom);
                    float mid_x = (min_x + max_x) * 0.5f;

                    // Piece 1: shifted to right for points on low side
                    ImVec2 p00_1 = v00.pos;
                    if (p00_1.x < mid_x)
                    {
                        p00_1.x += wrap_w;
                    }
                    ImVec2 p10_1 = v10.pos;
                    if (p10_1.x < mid_x)
                    {
                        p10_1.x += wrap_w;
                    }
                    ImVec2 p11_1 = v11.pos;
                    if (p11_1.x < mid_x)
                    {
                        p11_1.x += wrap_w;
                    }
                    ImVec2 p01_1 = v01.pos;
                    if (p01_1.x < mid_x)
                    {
                        p01_1.x += wrap_w;
                    }

                    list->PrimReserve(6, 4);
                    ImDrawIdx idx = (ImDrawIdx)list->_VtxCurrentIdx;
                    list->PrimWriteIdx(idx);
                    list->PrimWriteIdx((ImDrawIdx)(idx + 1));
                    list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                    list->PrimWriteIdx(idx);
                    list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                    list->PrimWriteIdx((ImDrawIdx)(idx + 3));
                    list->PrimWriteVtx(p00_1, v00.uv, v00.col);
                    list->PrimWriteVtx(p10_1, v10.uv, v10.col);
                    list->PrimWriteVtx(p11_1, v11.uv, v11.col);
                    list->PrimWriteVtx(p01_1, v01.uv, v01.col);

                    // Piece 2: shifted to left for points on high side
                    ImVec2 p00_2 = v00.pos;
                    if (p00_2.x > mid_x)
                    {
                        p00_2.x -= wrap_w;
                    }
                    ImVec2 p10_2 = v10.pos;
                    if (p10_2.x > mid_x)
                    {
                        p10_2.x -= wrap_w;
                    }
                    ImVec2 p11_2 = v11.pos;
                    if (p11_2.x > mid_x)
                    {
                        p11_2.x -= wrap_w;
                    }
                    ImVec2 p01_2 = v01.pos;
                    if (p01_2.x > mid_x)
                    {
                        p01_2.x -= wrap_w;
                    }

                    list->PrimReserve(6, 4);
                    idx = (ImDrawIdx)list->_VtxCurrentIdx;
                    list->PrimWriteIdx(idx);
                    list->PrimWriteIdx((ImDrawIdx)(idx + 1));
                    list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                    list->PrimWriteIdx(idx);
                    list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                    list->PrimWriteIdx((ImDrawIdx)(idx + 3));
                    list->PrimWriteVtx(p00_2, v00.uv, v00.col);
                    list->PrimWriteVtx(p10_2, v10.uv, v10.col);
                    list->PrimWriteVtx(p11_2, v11.uv, v11.col);
                    list->PrimWriteVtx(p01_2, v01.uv, v01.col);
                }
                else
                {
                    list->PrimReserve(6, 4);
                    ImDrawIdx idx = (ImDrawIdx)list->_VtxCurrentIdx;
                    list->PrimWriteIdx(idx);
                    list->PrimWriteIdx((ImDrawIdx)(idx + 1));
                    list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                    list->PrimWriteIdx(idx);
                    list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                    list->PrimWriteIdx((ImDrawIdx)(idx + 3));
                    list->PrimWriteVtx(v00.pos, v00.uv, v00.col);
                    list->PrimWriteVtx(v10.pos, v10.uv, v10.col);
                    list->PrimWriteVtx(v11.pos, v11.uv, v11.col);
                    list->PrimWriteVtx(v01.pos, v01.uv, v01.col);
                }
            }
            else
            {
                float min_x = std::min({v00.pos.x, v10.pos.x, v11.pos.x, v01.pos.x});
                float max_x = std::max({v00.pos.x, v10.pos.x, v11.pos.x, v01.pos.x});
                float min_y = std::min({v00.pos.y, v10.pos.y, v11.pos.y, v01.pos.y});
                float max_y = std::max({v00.pos.y, v10.pos.y, v11.pos.y, v01.pos.y});

                if (max_x < 0.0f || min_x > dispw || max_y < 0.0f || min_y > background_bottom)
                {
                    continue;
                }

                list->PrimReserve(6, 4);
                ImDrawIdx idx = (ImDrawIdx)list->_VtxCurrentIdx;
                list->PrimWriteIdx(idx);
                list->PrimWriteIdx((ImDrawIdx)(idx + 1));
                list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                list->PrimWriteIdx(idx);
                list->PrimWriteIdx((ImDrawIdx)(idx + 2));
                list->PrimWriteIdx((ImDrawIdx)(idx + 3));
                list->PrimWriteVtx(v00.pos, v00.uv, v00.col);
                list->PrimWriteVtx(v10.pos, v10.uv, v10.col);
                list->PrimWriteVtx(v11.pos, v11.uv, v11.col);
                list->PrimWriteVtx(v01.pos, v01.uv, v01.col);
            }
        }
    }

    if (performance_enabled(67)) list->PopClipRect();
    list->PopTexture();
}

static constexpr int orbit_segments = 81;

struct ModelOrbitSample
{
    Cartesian2D screen;
    double depth;
};

static void draw_model_orbit(const std::array<ModelOrbitSample, orbit_segments + 1>& samples,
    ImU32 color, ImGuiIO& io)
{
    double nearest = INFINITY, farthest = -INFINITY;
    for (const auto& sample : samples)
    {
        if (!std::isfinite(sample.depth)) continue;
        nearest = std::min(nearest, sample.depth);
        farthest = std::max(farthest, sample.depth);
    }
    const double span = farthest - nearest;
    const double depth_precision = 8 * std::numeric_limits<double>::epsilon() * std::max(fabs(nearest), fabs(farthest));
    const bool has_depth = span > depth_precision;
    // The midpoint of the projected depth range passes through the ellipse's center.
    const double middle = nearest + span * 0.5;
    const ImU32 far_alpha = (color >> IM_COL32_A_SHIFT) * 3 / 4;
    const ImU32 far_color = (color & ~IM_COL32_A_MASK) | (far_alpha << IM_COL32_A_SHIFT);

    for (size_t j = 1; j < samples.size(); ++j)
    {
        const auto& a = samples[j - 1];
        const auto& b = samples[j];
        if (!projected_position_available(a.screen.x, a.screen.y)
            || !projected_position_available(b.screen.x, b.screen.y)) continue;
        const bool far_side = has_depth && (a.depth + b.depth) * 0.5 > middle;
        wrapped_line(ImVec2(a.screen.x, a.screen.y), ImVec2(b.screen.x, b.screen.y), far_side ? far_color : color, io);
    }
}

void draw_objects()
{
    if (!ncelobjs) return;

    biggest_cel = nullptr;
    bigcel_sz = 0;

    if (view_mode == vm_system)
    {
        draw_system_view();
        return;
    }

    int i, j, n, pass;
    double step, dispw = dispcx*2, disph = dispcy*2;
    const bool model_view = view_mode == vm_model;
    lmasslim = lbllsys_mass_lim*1000;
    static FrameScratch<std::pair<double, CelestialObject*>> layered_scratch;
    std::vector<std::pair<double, CelestialObject*>> local_layered;
    auto& to_draw_layered = frame_scratch_enabled()
        ? layered_scratch.acquire(reinterpret_cast<uintptr_t>(mycenobj), dispcx * 2, dispcy * 2) : local_layered;
    global_magshift = -log(global_brightness) * invlogmagnbase;
    myeq = (whereami >= 0) ? cels[whereami]->equinox_RA : 0;

    if (whereami >= 0 && cels[whereami]->typeclass() == class_star)
    {
        if (view_mode == vm_horizon) view_mode = vm_spaceship;
    }
    if (whereami >= 0 && trackidx == whereami) trackidx = -1;

    mag_limit_adjusted = log(pow(magnbase, normal_best_mag_limit)*global_brightness*zoom) * invlogmagnbase;

    Point viewer_pole = to_viewer_plane(yaxis);
    Rotation viewer_plane = align_points_3d(viewer_pole, yaxis, center);

    ImGuiIO& io = ImGui::GetIO();

    // Once per frame, ahead of any disc: every disc drawn below asks this list who might be
    // The eclipse caster list every disc below consults is rebuilt earlier than this, at the top
    // of the projection pass in compute_object_draw_coordinates(), because sky brightness depends on it too
    // and is settled before any of this runs. See refresh_eclipse_casters() near draw_sphere_gpu().

    // Orbits
    std::array<ModelOrbitSample, orbit_segments + 1> model_orbit;
    const Point view_forward = model_view && show_orbits
        ? Point(Cartesian2D(), 1, azimuth + azimuth_correction, altitude, 1) : Point();
    if (show_orbits && show_localsys) for (int index : frame_orbit_candidates())
    {
        i = index;
        if (cels[i]->deleted || !object_passes_exoplanet_filter(cels[i])) continue;
        if (!cels[i]->orbit) continue;
        if (model_view && !projected_position_available(cels[i]->drawnx, cels[i]->drawny)) continue;
        if (cels[i]->cenobj != mycenobj && (whereami<0 || cels[i]->orbit->center != cels[whereami])) continue;
        if (cels[i]->orbit->center == mycenobj && cels[i]->mass < lmasslim) continue;

        Color col = cels[i]->typeclass() == class_star
            ? Color::color_from_star(fmin(vmag_cache[i] + 5, -4), (Star*)cels[i], cels[i]->BV_color)
            : Color::color_from_magnitude_indices(fmin(vmag_cache[i] + 5, -4), cels[i]->BV_color);
        RGB3 rgb = Color::rgb_from_color(col, 1);
        if (whtbkgd) rgb.invert_luminance();
        ImU32 imcol = (i==selected) ? global_style.selected_orbit_color : IM_COL32(rgb.r, rgb.g, rgb.b, 64);
        CelestialLocation was = cels[i]->location;
        bool is_star = (cels[i]->typeclass() == class_star),
            is_moon = (cels[i]->typeclass() == class_moon),
            is_sat = (cels[i]->typeclass() == class_satellite),
            is_comet = (cels[i]->typeclass() == class_comet);

        // One period covers a closed orbit exactly once. An open one has no period to cover, so
        // trace a human span of it instead: the loop below runs forward from now, so give it a
        // hundred and twenty years of the comet's path rather than pretend to draw a curve that
        // in truth runs to infinity at both ends.
        step = cels[i]->orbit->period
            ? (cels[i]->orbit->period / orbit_segments)
            : (120 * oneyear / orbit_segments);

        double viewer_distance = cels[i]->tmprel.magnitude();
        double light_travel_time = model_view ? 0 : viewer_distance / speed_of_light;

        Cartesian2D lastcart(cels[i]->drawnx, cels[i]->drawny);
        for (j = model_view ? 0 : -4; j <= orbit_segments; ++j)
        {
            if (is_star)
                ((Star*)cels[i])->update_location(simnow + step*j - light_travel_time);
            else if (is_moon)
                ((Moon*)cels[i])->update_location(simnow + step*j - light_travel_time);
            else if (is_sat)
                ((Satellite*)cels[i])->update_location(simnow + step*j - light_travel_time);
            else if (is_comet)
                ((Comet*)cels[i])->update_location(simnow + step*j - light_travel_time);
            else
                ((Planet*)cels[i])->update_location(simnow + step*j - light_travel_time);

            CelestialLocation orbrel = cels[i]->location - here;

            Point rel = rotate3D(Point(orbrel), center, viewer_plane.v, -viewer_plane.a);

            Cartesian2D cart;
            try
            {
                cart = Cartesian2D(rel, azimuth+azimuth_correction, altitude, zoom);
                cart.x = dispcx + cart.x * dispcx; cart.y = dispcy + cart.y * dispcx;

                double dx1 = cart.x, dy1 = cart.y, dx2 = lastcart.x, dy2 = lastcart.y;

                if (!model_view && lastcart.x >= -200 && lastcart.y >= -200 && cart.x >= -200 && cart.y >= -200)
                    wrapped_line(ImVec2(dx1, dy1), ImVec2(dx2, dy2), imcol, io);
            }
            catch (...)
            {
                cart.x = cart.y = -1e9;
            }

            if (model_view)
            {
                const double depth = rel.x * view_forward.x + rel.y * view_forward.y + rel.z * view_forward.z;
                model_orbit[j] = {cart, depth};
            }
            else lastcart = cart;
        }
        cels[i]->location = was;
        if (model_view) draw_model_orbit(model_orbit, imcol, io);
    }

    // Grid and backdrop labels belong behind celestial objects.
    draw_cached_labels();
    CelestialObject* horizon_body = view_mode == vm_horizon && whereami >= 0 ? cels[whereami] : nullptr;
    const bool cull_at_horizon = horizon_body && !dragging && !has_mapped_horizon(horizon_body);
    double cutoff_alt = 0;
    if (cull_at_horizon)
    {
        cutoff_alt = uses_gaseous_map(horizon_body->type) ? -25 * fiftyseventh : reference_horizon(horizon_body).elevation();
    }
    // Collect visible objects before painting either their discs or labels.
    for (pass=0; pass<=1; pass++) for (int index : frame_draw_candidates())
    {
        i = index;
        if (cels[i]->deleted || !object_passes_exoplanet_filter(cels[i])) continue;
        if (!planetary_system_is_active(cels[i])) continue;
        cels[i]->drawnxmin = cels[i]->drawnxmax = cels[i]->drawnymin = cels[i]->drawnymax = -1e9;
        if (exclude_observing_object(cels[i])) continue;
        if (view_mode == vm_model && (!projected_position_available(cels[i]->drawnx, cels[i]->drawny)
            || !model_object_resolved(cels[i]))) continue;

        if (!pass && fabs(bloomrad_cache[i]) > 3) continue;
        else if (pass && fabs(bloomrad_cache[i]) <= 3) continue;

        if (i>=0 && i != selected)             // always include selection
        {
            const auto cls = cels[i]->typeclass();
            // A comet is drawn far larger than the head this test is looking at: the tail can lie
            // across the whole screen with the nucleus itself well off the edge of it, and those are
            // precisely the passes worth watching. angular_radius[] knows only about the nucleus and
            // would throw the comet away here, so give it a wide berth of screens instead and let
            // draw_comet() clip its own geometry. A comet behind the camera still fails this: the
            // sentinel for that is -1e29, several orders past the window below.
            if (cls == class_comet)
            {
                if (cels[i]->drawnx < -4*dispw || cels[i]->drawnx > 5*dispw)
                {
                    continue;
                }
                if (cels[i]->drawny < -4*disph || cels[i]->drawny > 5*disph)
                {
                    continue;
                }
            }
            // The sky map wraps longitude around the observer. Its screen bounds
            // below also cover objects on the far side of the perspective camera.
            else if (view_mode != vm_skymap && (angular_radius[i]*zoom >= sphere_rad_threshold
                || ((cls == class_planet || cls == class_moon)
                    && ((Planet*)cels[i])->ring_radius > cels[i]->get_equatorial_radius())))
            {
                // A large body or nearby planet whose center may be off screen or even behind
                // the camera plane (cz <= 0) while its surface or horizon is still visible in the view.
                Point cel_azrot = rotate3D(to_viewer_plane(cels[i]->tmprel), center, yaxis, -(azimuth + azimuth_correction));
                const bool refracted = view_mode == vm_horizon && whereami > 0
                    && uses_rocky_map(cels[whereami]->type)
                    && static_cast<Planet*>(cels[whereami])->get_surface_pressure() > 0;
                Point camera_space = rotate3D(refracted ? refract_true_point(cel_azrot) : cel_azrot,
                    center, xaxis, altitude);
                double d = camera_space.magnitude();
                double obj_r = cels[i]->get_equatorial_radius();
                if ((cls == class_planet || cls == class_moon)
                    && ((Planet*)cels[i])->ring_radius > obj_r)
                {
                    obj_r = ((Planet*)cels[i])->ring_radius;
                }
                else
                {
                    obj_r *= 1.25;
                }

                if (d > obj_r)
                {
                    if (camera_space.z <= -obj_r)
                    {
                        continue;
                    }
                    double alpha = asin(std::min(1.0, obj_r / d));
                    double theta = atan2(hypot(camera_space.x, camera_space.y), camera_space.z);
                    double theta_min = std::max(0.0, theta - alpha);

                    double r_diag = sqrt(dispcx * dispcx + dispcy * dispcy) / (dispcx * zoom);
                    // Glare has a pixel extent; a fixed angular margin grows with magnification.
                    const double glare_margin = std::min(0.2, (3 * max_flare + 2 * max_bloomrad) / (dispcx * zoom));
                    double max_half_fov = atan(r_diag) + glare_margin;
                    if (theta_min > max_half_fov && (cls != class_star || !stellar_flare_reaches_viewport(i)))
                    {
                        continue;
                    }
                }
            }
            else
            {
                double x_margin = max_bloomrad, y_margin = max_bloomrad;
                if (view_mode == vm_skymap)
                {
                    const double angle = std::max(angular_radius[i], sky_map_ring_angle(cels[i]));
                    const double pixels_per_radian = dispcx * zoom / _pi;
                    const double radius = angle * pixels_per_radian;
                    if (radius >= sky_map_min_disc_radius)
                    {
                        const Point& direction = cels[i]->viewrel;
                        const double distance = direction.magnitude();
                        const double cos_latitude = distance > 0 ? hypot(direction.x, direction.z) / distance : 1;
                        const double sine = std::sin(angle);
                        const double longitude = sine < cos_latitude ? std::asin(sine / cos_latitude) : _pi;
                        x_margin += longitude * pixels_per_radian;
                        y_margin += radius;
                    }
                }
                if ((cels[i]->drawnx < -x_margin || cels[i]->drawnx >= dispw + x_margin
                    || cels[i]->drawny < -y_margin || cels[i]->drawny >= disph + y_margin)
                    && (cls != class_star || !stellar_flare_reaches_viewport(i)))
                {
                    continue;
                }
            }

            // The projected direction already includes refraction. Keep the object
            // until its upper limb falls below the reference horizon.
            if (cull_at_horizon && angular_radius[i] < sphere_rad_threshold)
            {
                const Point& direction = cels[i]->viewrel;
                const double elevation = direction.squared_magnitude() > 0
                    ? atan2(direction.y, hypot(direction.x, direction.z)) : cels[i]->Decl_as_radians_refracted(here);
                if (elevation + angular_radius[i] < cutoff_alt) continue;
            }

            xycoord = ImVec2(cels[i]->drawnx, cels[i]->drawny);
            appmag = vmag_cache[i] - sky_mag_shift;

            Star *istar = cls == class_star ? static_cast<Star*>(cels[i]) : nullptr;
            if (istar && view_mode != vm_model)
            {
                if (appmag > mag_limit_adjusted && i
                    && (!istar->is_universally_visible())
                    && (angular_radius[i] < 0.01*fiftyseventh)
                    && (cbolbls_selected_idx != lbltype_planets  || istar->get_planet_count() < planets_lblcut)
                    && (cbolbls_selected_idx != lbltype_planethz || !istar->get_hz_planet_count()))
                    continue;
            }
        }

        bloomrad = fabs(bloomrad_cache[i]);
        bloomrad = fmin(max_bloomrad, bloomrad);

        const double distance = cels[i]->get_horizon_distance();
        to_draw_layered.emplace_back(std::isfinite(distance) ? distance : 0.0, cels[i]);
        discinstead[i] = true;
        if (!cels[1]) return;
    }

    if (!cels[1]) return;

    // Use the same projected candidates as the painter, irrespective of distance order.
    BrighterLabelNeighbors label_neighbors;
    if (show_labels || lbl_localsys || label_galaxies || label_favestars || selected >= 0)
    {
        for (const auto& layer : to_draw_layered)
        {
            CelestialObject* object = layer.second;
            if (!BrighterLabelNeighbors::in_range(object) || (!show_localsys && object->cenobj == mycenobj)) continue;
            if (object->typeclass() == class_satellite && (!show_sats || !object->orbit || !object->orbit->center
                || !satellite_marker_in_range(object))) continue;
            label_neighbors.add(object);
        }
        label_neighbors.sort_by_brightness();
    }

    // Paint each label immediately after its object, before any nearer disc.
    std::stable_sort(to_draw_layered.begin(), to_draw_layered.end(), [](const auto &a, const auto &b)
    {
        return a.first > b.first;
    });
    n = to_draw_layered.size();
    for (j=0; j<n; j++)
    {
        paint_single_object(to_draw_layered[j].second->seqno, &label_neighbors);
        draw_cached_labels();
        if (!cels[1]) return;
    }

}

void draw_system_view()
{
    int i, j, n = lsyscache.size();
    const auto display_radius = [](const CelestialObject *object, double reference, double base, double multiplier)
    {
        const double radius = object->volumetric_mean_radius;
        const double offset = radius > 0 && std::isfinite(radius) ? log(radius / reference) * multiplier : 0.0;
        return fmax(4.0, base + offset);
    };
    const auto draw_system_object = [](CelestialObject *object, double radius)
    {
        const auto cls = object->typeclass();
        if (object->volumetric_mean_radius > 0 && std::isfinite(object->volumetric_mean_radius))
        {
            const int drawn_radius = draw_sphere(object, radius);
            if (drawn_radius > 0 && (cls == class_planet || cls == class_moon))
            {
                Map* texture = object->get_day_map();
                if (!texture || !texture->is_complete())
                {
                    ImDrawList* draw = ImGui::GetBackgroundDrawList();
                    const ImVec2 center((int)object->drawnx, (int)object->drawny);
                    const float height = std::clamp(float(radius * .55), 5.0f, 12.0f);
                    const float width = height * .7f;
                    const ImU32 frame = IM_COL32(224, 254, 245, 255);
                    const ImU32 border = IM_COL32(0, 24, 16, 255);
                    const ImU32 sand = IM_COL32(255, 192, 110, 255);
                    // draw->AddCircleFilled(center, height + 3, IM_COL32(0, 0, 0, 210));
                    for (float sign : {-1.0f, 1.0f})
                    {
                        const float y = center.y + sign * height;
                        const float y1 = center.y + sign * (height+2);

                        draw->AddLine(ImVec2(center.x - width - 2, y1 + sign), ImVec2(center.x + width + 2, y1 + sign), border, 2);
                        draw->AddLine(ImVec2(center.x - width, y), ImVec2(center.x - 1, center.y), border);
                        draw->AddLine(ImVec2(center.x + width, y), ImVec2(center.x + 1, center.y), border);

                        draw->AddLine(ImVec2(center.x - width - 1, y1), ImVec2(center.x + width + 1, y1), frame, 2);
                        draw->AddLine(ImVec2(center.x - width - 1, y), ImVec2(center.x + width + 1, y), frame, 2);
                        draw->AddLine(ImVec2(center.x - width, y), center, frame);
                        draw->AddLine(ImVec2(center.x + width, y), center, frame);
                    }
                    draw->AddTriangleFilled(ImVec2(center.x - width * .55f, center.y - height * .55f),
                                            ImVec2(center.x + width * .55f, center.y - height * .55f),
                                            center, sand);
                    draw->AddTriangleFilled(ImVec2(center.x, center.y + height * .6f),
                                            ImVec2(center.x + width - 1, center.y + height - 1),
                                            ImVec2(center.x - width + 1, center.y + height - 1), sand);
                }
            }
            return;
        }
        // Missing physical dimensions still get a visible schematic marker.
        ImDrawList *draw = ImGui::GetBackgroundDrawList();
        const ImVec2 position(object->drawnx, object->drawny);
        object->drawnxmin = position.x - radius;
        object->drawnxmax = position.x + radius;
        object->drawnymin = position.y - radius;
        object->drawnymax = position.y + radius;
        object->onscreen = true;
        const ImU32 outline = global_style.objlbl_color;
        draw->AddCircleFilled(position, radius, IM_COL32(96, 96, 96, 255));
        draw->AddCircle(position, radius, outline);
        const ImVec2 text = ImGui::CalcTextSize("?");
        draw->AddText(ImVec2(fmax(text.x * 0.5 + 2.0, position.x) - text.x * 0.5,
            position.y - text.y * 0.5), outline, "?");
    };

    const double padding = dispcy / 20;
    double selrad = 0, selected_scale = 1;
    int num_stars = 0;
    for (i=0; i<n; i++) if (lsyscache[i]->typeclass() == class_star) num_stars++;
    if (!num_stars) return;
    const double title_bottom = ImGui::GetFontSize() + 10;
    const double row_height = std::max(0.0, (dispcy * 2 - title_bottom) / num_stars);
    ImFont* row_font = global_font ? global_font : ImGui::GetFont();
    const double label_height = lbl_localsys ? std::min(global_font_size, row_height / 3) : 0.0;
    const double row_radius = std::max(0.0, (row_height - label_height - 8) * .5);
    if (row_radius <= 0) return;

    for (i=0; i<num_stars; i++)
    {
        if (lsyscache[i]->deleted) continue;
        Star *s = (Star*)lsyscache[i];          // Since stars get listed first, we don't have to check the type class.
        if (!(s->volumetric_mean_radius > 0) || !std::isfinite(s->volumetric_mean_radius))
        {
            s->estimate_radius();
        }
        s->drawnx = std::max(-dispcx / 29.0, -row_radius * .4);
        s->drawny = title_bottom + (i + .5) * row_height - label_height * .5;

        // dry run - find planetary system scaling
        double sdrad = std::min(row_radius, display_radius(s, solar_radius, dispcy/std::max(2, num_stars), 20.0));
        double cursor = s->drawnx + sdrad + padding;
        static FrameScratch<int> planet_centers_scratch, planet_radii_scratch;
        std::vector<int> local_plcenx, local_plxrad;
        auto& plcenx = frame_scratch_enabled()
            ? planet_centers_scratch.acquire(reinterpret_cast<uintptr_t>(mycenobj), dispcx * 2, dispcy * 2) : local_plcenx;
        auto& plxrad = frame_scratch_enabled()
            ? planet_radii_scratch.acquire(reinterpret_cast<uintptr_t>(mycenobj), dispcx * 2, dispcy * 2) : local_plxrad;
        int first_hz_planet = 99999, last_hz_planet = -1;

        for (j=num_stars; j<n; j++)
        {
            if (lsyscache[j]->deleted || !object_passes_exoplanet_filter(lsyscache[j])) continue;
            cel_obj_class cls = lsyscache[j]->typeclass();
            if (cls != class_planet) continue;

            Planet *p = (Planet*)lsyscache[j];
            if (!p->counts_for_host_statistics()) continue;
            if (!p->orbit || p->orbit->center != s) continue;
            p->ensure_environment();
            p->drawny = s->drawny;
            double pdrad = std::min(row_radius, display_radius(p, earth_radius, dispcx/10, 10.0));
            double pdradr = (p->ring_radius) ? (pdrad*2) : pdrad;
            p->drawnx = cursor + pdradr;
            plcenx.push_back(p->drawnx);
            plxrad.push_back(pdradr);
            int plidx = plcenx.size()-1;

            if (p->is_in_con_HZ())
            {
                if (first_hz_planet > plidx)
                {
                    first_hz_planet = plidx;
                    // std::cout << "First HZ planet: " << p->name << " x=" << p->drawnx << std::endl;
                }
                if (last_hz_planet < plidx)
                {
                    last_hz_planet = plidx;
                    // std::cout << "Last HZ planet: " << p->name << " x=" << p->drawnx << p->name << std::endl;
                }
            }

            // std::cout << p->name << " cursor=" << cursor << " + pdrad=" << pdrad << " + pdrad=" << pdrad;           // deliberately twice
            cursor = p->drawnx + pdradr + padding;
            // std::cout << " + padding=" << padding << " = " << cursor << std::endl;
        }

        // compute scaling
        // std::cout << "cursor=" << cursor << ", width=" << (dispcx*2) << std::endl << std::endl;
        double curscale = fmin(1, dispcx*2.0 / cursor);         // do not expand system if already fits

        // Show habitable zone at-a-glance (BROKEN).
        if (0 && first_hz_planet <= last_hz_planet)
        {
            int x1 = plcenx[first_hz_planet] - plxrad[first_hz_planet];
            int x2 = plcenx[last_hz_planet] + plxrad[last_hz_planet] + padding;

            int y1 = s->drawny - sdrad * 0.7;
            int y2 = s->drawny + sdrad * 0.7;

            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(x1*curscale,y1), ImVec2(x2*curscale,y2),
                IM_COL32(0, 255, 192, 32));
        }

        // actual draw with scaling applied
        sdrad *= curscale;
        if (s->seqno == selected)
        {
            selrad = sdrad;
            selected_scale = curscale;
        }
        if (selected == s->seqno)
        {
            ImGui::GetBackgroundDrawList()->AddCircle(ImVec2(s->drawnx, s->drawny), sdrad+2, global_style.selected_color, 0, 2);
        }
        cursor = s->drawnx + sdrad + padding*curscale;
        if (lbl_localsys)
        {
            const char *dispname = s->name;
            if (s->local_name.size()) dispname = s->local_name.c_str();
            int disph = dispcy * 2;
            ImFont *font = row_font;
            double lfontsz = label_height;

            ImVec2 lsz = font->CalcTextSizeA(lfontsz, FLT_MAX, 0, dispname);
            int dy = s->drawny+sdrad+1;
            if (s->drawny < disph && dy > disph-lsz.y) dy = disph-lsz.y;
            #if cache_labels
            DrawLabel llbl;
            llbl.font = font;
            llbl.fontsz = lfontsz;
            llbl.pos = ImVec2(fmax(0, s->drawnx - lsz.x/2), dy);
            llbl.color = Color::ensure_wcag_contrast(
                    (s->seqno == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true);
            llbl.text = dispname;
            labels2draw.push_back(llbl);

            #else
            ImGui::GetBackgroundDrawList()->AddText(font, lfontsz, ImVec2(fmax(0, s->drawnx - lsz.x/2), dy),
                Color::ensure_wcag_contrast(
                    (s->seqno == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true),
                dispname);
            #endif
        }

        for (j=num_stars; j<n; j++)             // Stars always get listed first, so we can easily skip ahead to the planets.
        {
            if (lsyscache[j]->deleted || !object_passes_exoplanet_filter(lsyscache[j])) continue;
            cel_obj_class cls = lsyscache[j]->typeclass();
            if (cls != class_planet) continue;

            Planet *p = (Planet*)lsyscache[j];
            if (!p->orbit || p->orbit->center != s) continue;
            if (!p->counts_for_host_statistics()) continue;
            p->drawny = s->drawny;
            double pdrad = std::min(row_radius, display_radius(p, earth_radius, dispcx/10, 10.0)) * curscale;
            double pdradr = (p->ring_radius) ? (pdrad*2) : pdrad;
            p->drawnx = cursor + pdradr;
            draw_system_object(p, pdrad);
            if (p->seqno == selected || (selected > 0 && cels[selected] && cels[selected]->orbit && cels[selected]->orbit->center == p))
            {
                selrad = pdrad;
                selected_scale = curscale;
            }
            if (selected == p->seqno)
            {
                ImGui::GetBackgroundDrawList()->AddCircle(ImVec2(p->drawnx, p->drawny), pdrad+2, global_style.selected_color, 0, 2);
            }
            cursor = p->drawnx + pdradr + padding * curscale;
            // std::cout << "Draw " << p->name << " at " << p->drawnx << "," << p->drawny << std::endl;

            if (lbl_localsys)
            {
                const char *dispname = p->name;
                int disph = dispcy * 2;
                ImFont *font = row_font;
                double lfontsz = label_height;

                ImVec2 lsz = font->CalcTextSizeA(lfontsz, FLT_MAX, 0, dispname);
                int dy = p->drawny+pdrad+1;
                if (p->drawny < disph && dy > disph-lsz.y) dy = disph-lsz.y;
                #if cache_labels
                DrawLabel llbl;
                llbl.font = font;
                llbl.pos = ImVec2(p->drawnx - lsz.x/2, dy);
                llbl.color = Color::ensure_wcag_contrast(
                        (p->seqno == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true);
                llbl.text = dispname;
                labels2draw.push_back(llbl);

                if (p->is_in_con_HZ() && dy + 2 * lsz.y + 5 <= title_bottom + (i + 1) * row_height)
                {
                    std::string hz = "Habitable Zone";
                    llbl.pos.y += lsz.y + 5;
                    lsz = font->CalcTextSizeA(lfontsz, FLT_MAX, 0, hz.c_str());
                    llbl.pos.x = p->drawnx - lsz.x/2;
                    llbl.color = Color::ensure_wcag_contrast(IM_COL32(0, 255, 0, 128), whtbkgd, 4.5, -1, true);
                    llbl.text = hz;
                    labels2draw.push_back(llbl);
                }

                #else
                ImGui::GetBackgroundDrawList()->AddText(font, lfontsz, ImVec2(p->drawnx - lsz.x/2, dy),
                    Color::ensure_wcag_contrast(
                        (p->seqno == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true),
                    dispname);
                #endif
            }
        }

        draw_system_object(s, sdrad);
    }

    if (selected >= 0 && selrad)
    {
        const double curscale = selected_scale;
        if (CelestialObject* csel = cels[selected])
        {
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0,title_bottom), ImVec2(dispcx*2,dispcy*2), IM_COL32(0,0,0,128));
            while (csel->typeclass() == class_moon && csel->orbit) csel = csel->orbit->center;
            draw_system_object(csel, selrad);

            // Moons.
            double moonx = csel->drawnx;
            double moony = csel->drawny + selrad*2 + padding;
            double next_moony = moony;
            double moonrad;

            // Count them.
            int num_moons = 0;
            for (j=num_stars; j<n; j++)
            {
                if (lsyscache[j]->deleted || !object_passes_exoplanet_filter(lsyscache[j])) continue;
                if (lsyscache[j]->typeclass() == class_moon)
                {
                    Moon *m = (Moon*)lsyscache[j];
                    if (m->orbit && m->orbit->center == csel) num_moons++;
                }
            }

            if (num_moons > 3)
                moonx = fmax(moonx*0.5, moonx - 0.5*selrad*(num_moons-3));
            double origmx = moonx;

            for (j=num_stars; j<n; j++)
            {
                if (lsyscache[j]->deleted || !object_passes_exoplanet_filter(lsyscache[j])) continue;
                cel_obj_class cls = lsyscache[j]->typeclass();
                if (cls != class_moon) continue;

                Moon *m = (Moon*)lsyscache[j];
                if (!m->orbit || m->orbit->center != csel) continue;

                m->drawnx = moonx;
                m->drawny = moony;
                moonrad = (display_radius(m, earth_radius, dispcx/13, 5.0)) * curscale;
                draw_system_object(m, moonrad);
                next_moony = fmax(next_moony, moony + moonrad*2 + padding);
                if (m->seqno == selected) selrad = moonrad;

                moonx += moonrad*2 + padding;
                if (moonx > dispcx*2 - moonrad*2 - padding)
                {
                    moonx = origmx;
                    moony = next_moony;
                }

                if (lbl_localsys && moon_label_separated(m))
                {
                    const char *dispname = m->name;
                    int disph = dispcy * 2;
                    ImVec2 lsz = ImGui::CalcTextSize(dispname);
                    int dy = m->drawny+moonrad+1;
                    if (m->drawny < disph && dy > disph-lsz.y) dy = disph-lsz.y;
                    #if cache_labels
                    DrawLabel llbl;
                    llbl.font = global_font;
                    llbl.pos = ImVec2(m->drawnx - lsz.x/2, dy);
                    llbl.color = Color::ensure_wcag_contrast(
                            (i == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true);
                    llbl.text = dispname;
                    labels2draw.push_back(llbl);
                    #else
                    ImGui::GetBackgroundDrawList()->AddText(global_font, global_font_size, ImVec2(m->drawnx - lsz.x/2, dy),
                        Color::ensure_wcag_contrast(
                            (i == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true),
                        dispname);
                    #endif
                }
            }

            csel = cels[selected];
            ImGui::GetBackgroundDrawList()->AddCircle(ImVec2(csel->drawnx, csel->drawny), selrad+2, global_style.selected_color, 0, 2);
        }
    }
}

ImVec2 sc_drawcoords(CelestialObject *obj, CelestialObject *cel, bool update_drawnxy = true)
{
    Point relloc = obj->location.local_position - cel->location.local_position;
    relloc = rotate3D(relloc, center, cel->location.equatorial_plane.v, cel->location.equatorial_plane.a);
    relloc = rotate3D(relloc, center, yaxis, cel->timeofday());

    double lon = fmod(find_angle(relloc.z, -relloc.x) - azimuth, _pi*2);
    if (lon >  _pi) lon -= _pi*2;
    if (lon < -_pi) lon += _pi*2;
    double lat = fmod(find_angle(sqrt(relloc.x*relloc.x+relloc.z*relloc.z), relloc.y) - altitude, _pi*2);
    if (lat < -half_pi) lat += _pi*2;
    if (lat >  half_pi) lat -= _pi*2;

    int dx = dispcx + lon/sclk_scale;
    int dy = dispcy - lat/sclk_scale;

    if (update_drawnxy)
    {
        obj->drawnx = dx;
        obj->drawny = dy;
    }

    return ImVec2(dx,dy);
}

void sc_draw_object(CelestialObject *obj, CelestialObject *cel)
{
    ImVec2 objdxy = sc_drawcoords(obj, cel);
    cel_obj_class cls = obj->typeclass();
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* icon_draw = ImGui::GetBackgroundDrawList();
    const ImU32 icon_border = IM_COL32(0, 0, 0, 255);
    if (cls == class_planet || cls == class_moon)
    {
        const ImVec2 shadow(objdxy.x + 2, objdxy.y + 3);
        icon_draw->AddCircleFilled(shadow, ico_sz + 3, IM_COL32(0, 0, 0, 55));
        icon_draw->AddCircleFilled(shadow, ico_sz + 1, IM_COL32(0, 0, 0, 110));
    }

    int dx, dy;
    if (cls == class_star)
    {
        Color objcol = Color::color_from_star(0, (Star*)obj, obj->BV_color);
        objcol.normalize(255);
        ImU32 obj32 = IM_COL32((int)objcol.red, (int)objcol.green, (int)objcol.blue, 255);
        icon_draw->AddCircleFilled(objdxy, 11, icon_border);
        icon_draw->AddCircleFilled(objdxy, 10, obj32);
        double lstep = _pi / 9;
        double r = 20;
        int dx1 = objdxy.x, dx2, dy1 = objdxy.y - r, dy2;
        for (theta = lstep; theta <= _pi*2+0.001; theta += lstep)
        {
            dx2 = dx1;
            dy2 = dy1;
            r = 33 - r;
            dx1 = objdxy.x + r * sin(theta);
            dy1 = objdxy.y - r * cos(theta);
            icon_draw->AddLine(ImVec2(dx1,dy1), ImVec2(dx2,dy2), icon_border, 3);
            icon_draw->AddLine(ImVec2(dx1,dy1), ImVec2(dx2,dy2), obj32, 1);
        }
    }
    else if (cls == class_planet || cls == class_moon)
    {
        icon_draw->AddCircleFilled(objdxy, ico_sz + 1.5f, icon_border);
        if (view_mode == vm_bumpmap)
        {
            icon_draw->AddCircleFilled(objdxy, ico_sz, IM_COL32(204, 204, 204, 255));
            return;
        }
        spawn_texture_load(obj);

        Color objcol = Color::color_from_magnitude_indices(0, obj->BV_color + planet_bv_correction);
        objcol.normalize(255);
        int x, y;
        RGB3 rgb;
        double theta, phi;
        Map *day_map = obj->get_day_map();
        for (y = -ico_sz; y <= ico_sz; y++)
        {
            theta = half_pi * pow(fabs(y) / (ico_sz+1), 1) * sgn(y);
            int xsz = sqrt(ico_sz*ico_sz - y*y);

            for (x = -xsz; x <= xsz; x++)
            {
                phi = xsz ? half_pi / xsz * x : 0;
                if (day_map)
                {
                    rgb = day_map->color_at(theta, phi);
                }
                else
                {
                    rgb = RGB3(objcol.red, objcol.green, objcol.blue);
                }

                dx = objdxy.x + x;
                dy = objdxy.y - y;

                ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(dx,dy), ImVec2(dx+1,dy+1),
                    IM_COL32(rgb.r, rgb.g, rgb.b, 255)
                    );
            }
        }
    }
    else if (cls == class_satellite)
    {
        double line_of_sight = cel->location.local_position.get_distance_to_line(
            obj->location.local_position, obj->get_light_center()->location.local_position);
        int i = obj->seqno;

        ImU32 satcol = (i == selected)
            ? global_style.selected_color
            : ((line_of_sight < cel->volumetric_mean_radius)
                ? IM_COL32(128,  96,  64, 255)
                : IM_COL32(255, 255, 255, 255));

        draw_satellite_icon(ImVec2(objdxy.x + 2, objdxy.y + 3), IM_COL32(0, 0, 0, 140));
        bloomrad = draw_satellite_icon(objdxy, satcol);

        if (i == selected || i == trackidx)
        {
            dx = objdxy.x;
            dy = objdxy.y;
            ImU32 col = (i == trackidx) ? IM_COL32(255, 255, 255, 64) : global_style.selected_color;
            ImGui::GetBackgroundDrawList()->AddLine(ImVec2(dx,0), ImVec2(dx,dy-ln_spc), col);
            ImGui::GetBackgroundDrawList()->AddLine(ImVec2(0,dy), ImVec2(dx-ln_spc-circ_sz,dy), col);
            ImGui::GetBackgroundDrawList()->AddLine(ImVec2(dx,dy+ln_spc), ImVec2(dx,dispcy*2), col);
            ImGui::GetBackgroundDrawList()->AddLine(ImVec2(dx+ln_spc+circ_sz,dy), ImVec2(dispcx*2,dy), col);
        }

        if (show_labels)
        {
            const char *dispname = obj->name;
            ImVec2 sz = ImGui::CalcTextSize(dispname);
            #if cache_labels
            DrawLabel llbl;
            llbl.font = global_font;
            llbl.pos = ImVec2(obj->drawnx - sz.x/2, obj->drawny+bloomrad+1);
            llbl.color = Color::ensure_wcag_contrast(
                    (i == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true);
            llbl.text = dispname;
            labels2draw.push_back(llbl);
            #else
            ImGui::GetBackgroundDrawList()->AddText(global_font, global_font_size, ImVec2(obj->drawnx - sz.x/2, obj->drawny+bloomrad+1),
                Color::ensure_wcag_contrast(
                    (i == selected) ? global_style.selected_color : global_style.objlbl_color, whtbkgd, 4.5, -1, true),
                dispname);
            #endif
        }

        if (show_orbits && obj->orbit)
        {
            int dx1 = -1e9, dy1 = -1e9, dx2, dx2a, dy2;
            double sincewhen, hasta_la_pasta = simnow + 0.5*obj->orbit->period, stepf = obj->orbit->period / 30;
            bool satsunlit;

            for (sincewhen = simnow - 0.5*obj->orbit->period; sincewhen <= hasta_la_pasta; sincewhen += stepf)
            {
                ((Satellite*)obj)->update_location(sincewhen);
                objdxy = sc_drawcoords(obj, cel, false);
                dx2 = objdxy.x;
                dy2 = objdxy.y;

                line_of_sight = cel->location.local_position.get_distance_to_line(
                    obj->location.local_position, obj->get_light_center()->location.local_position);

                satsunlit = (line_of_sight < cel->volumetric_mean_radius);

                if (dx1 >= -1000 && dy1 >= 0)
                {
                    satcol = (i == selected)
                        ? global_style.selected_color
                        : (satsunlit
                            ? IM_COL32(128,  96,  64, 128)
                            : IM_COL32(255, 255, 255, 128));

                    dx2a = dx2;
                    if (dx2a < (dx1-dispcx)) dx2a += dispcx*2;
                    else if (dx2a > (dx1+dispcx)) dx2a -= dispcx*2;

                    wrapped_line(ImVec2(dx1,dy1), ImVec2(dx2,dy2), satcol, io);
                }

                dx1 = dx2;
                dy1 = dy2;
            }
            ((Satellite*)obj)->update_location(simnow);
        }
    }
}

static void compute_sunclock_rot_matrix(CelestialObject *cel, double rot_mat[16])
{
    Point e0 = rotate3D(Point(1, 0, 0), center, yaxis, -cel->timeofday());
    e0 = rotate3D(e0, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);

    Point e1 = rotate3D(Point(0, 1, 0), center, yaxis, -cel->timeofday());
    e1 = rotate3D(e1, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);

    Point e2 = rotate3D(Point(0, 0, 1), center, yaxis, -cel->timeofday());
    e2 = rotate3D(e2, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);

    rot_mat[0]  = e0.x; rot_mat[1]  = e0.y; rot_mat[2]  = e0.z; rot_mat[3]  = 0.0;
    rot_mat[4]  = e1.x; rot_mat[5]  = e1.y; rot_mat[6]  = e1.z; rot_mat[7]  = 0.0;
    rot_mat[8]  = e2.x; rot_mat[9]  = e2.y; rot_mat[10] = e2.z; rot_mat[11] = 0.0;
    rot_mat[12] = 0.0;  rot_mat[13] = 0.0;  rot_mat[14] = 0.0;  rot_mat[15] = 1.0;
}

static void draw_sunclock_surface(CelestialObject *cel)
{
    const auto cls = cel->typeclass();
    auto* lightcen = cel->get_light_center();
    const bool self_luminous = !lightcen || lightcen == cel;
    if (!lightcen) lightcen = cel;

    Color c = cls == class_star
        ? Color::color_from_star(0, (Star*)cel, cel->BV_color)
        : Color::color_from_planet(0, cel);
    Color daylight = lightcen->typeclass() == class_star
        ? Color::color_from_star(0, (Star*)lightcen, lightcen->BV_color)
        : Color::color_from_magnitude_indices(0, lightcen->BV_color);
    RGB3 prgb = Color::rgb_from_color(c, -1), rgb = prgb, nrgb(0,0,0);
    daylight.saturate(.25);
    daylight.normalize(1);

    int x, y, dx, dy, i, step=2, halfwid = 2 * static_cast<int>(dispcx / 2);
    double lat, lon, obl = 1.0 - cel->effective_oblateness(), elevation;
    // Opaque decks obscure geography; retain patchy weather over a visible surface.
    const bool hide_cloud_deck = cel->surf_map && (cel->overcast || !cel->clouds_are_transparent()
        || (cel->cloud_map && cel->cloud_map->mean_cloud_opacity() >= cloud_opacity_threshold));
    Map *map = hide_cloud_deck ? cel->surf_map : cel->get_day_map();
    // The day color can be a cloud composite. Read terrain from the surface map.
    Map *bump_map = cel->surf_map && cel->surf_map->has_bump_data() ? cel->surf_map : map;
    if (cel->night_map && cel->surf_map) cel->night_map->update_night_phase(cel->surf_map);
    // Without a night texture, dim the combined surface and clouds together.
    // A synthetic cloud-only night map would hide the surface behind black.
    Map *surface_night = cel->surface_night_map();
    Map *nmap = surface_night ? (hide_cloud_deck ? surface_night : cel->get_night_map()) : nullptr;
    Point land;
    bool dwh = false;

    if (cls == class_moon)
        dwh = (((Moon*)cel)->depth > zero_isnt_really_zero
            && ((Moon*)cel)->width > zero_isnt_really_zero
            && ((Moon*)cel)->height > zero_isnt_really_zero);

    // An eclipse crossing the map. Gathered once here, so a frame with nothing eclipsing anything
    // -- which is nearly every frame -- pays one short list walk rather than anything per pixel.
    ShadowCaster sc_casters[max_eclipse_casters];
    int n_sc_casters = self_luminous ? 0
        : gather_shadow_casters(cel, lightcen, sc_casters, max_eclipse_casters);
    double sc_light_r = lightcen ? lightcen->get_equatorial_radius() : 0;
    Point sc_light_pos = lightcen ? lightcen->location.local_position : Point();

    // How dark the middle of an umbra is allowed to get on the map. Totality really does cut the
    // direct light to essentially nothing, but a map is something you read: a pure black hole
    // punched through the coastline says less than a very dark patch you can still see the
    // geography through.
    const double sclk_umbra_floor = 0.12;

    double equatorial_radius, cos_theta, is_day = 1, is_night = 0;
    if (dwh)
        equatorial_radius = pow(((Moon*)cel)->depth * ((Moon*)cel)->width, 0.5) * .5;
    else
        equatorial_radius = cel->get_equatorial_radius();

    bool gpu_rendered = false;
    SunClockGpuInput sclk_in = {};
    sclk_in.sclk_scale = sclk_scale;
    sclk_in.azimuth = azimuth;
    sclk_in.altitude = altitude;
    sclk_in.zoom = zoom;

    sclk_in.day_map_texture = map ? gputex_for(map) : 0;
    sclk_in.night_map_texture = nmap ? gputex_for(nmap) : 0;
    sclk_in.thermal_vents = nmap && nmap == surface_night && !cel->night_map;
    sclk_in.bump_map_texture = gputex_bump_for(bump_map);

    sclk_in.fallback_color[0] = prgb.r / 255.0;
    sclk_in.fallback_color[1] = prgb.g / 255.0;
    sclk_in.fallback_color[2] = prgb.b / 255.0;

    sclk_in.daylight_tint[0] = daylight.red;
    sclk_in.daylight_tint[1] = daylight.green;
    sclk_in.daylight_tint[2] = daylight.blue;

    sclk_in.self_luminous = self_luminous;
    sclk_in.redlight_mode = false;

    if (dwh)
    {
        sclk_in.body_axes[0] = ((Moon*)cel)->width * 0.5;
        sclk_in.body_axes[1] = ((Moon*)cel)->height * 0.5;
        sclk_in.body_axes[2] = ((Moon*)cel)->depth * 0.5;
    }
    else
    {
        sclk_in.body_axes[0] = equatorial_radius;
        sclk_in.body_axes[1] = equatorial_radius * obl;
        sclk_in.body_axes[2] = equatorial_radius;
    }

    compute_sunclock_rot_matrix(cel, sclk_in.rot_matrix);

    Point to_light = lightcen ? (lightcen->location.local_position - cel->location.local_position) : Point();
    double d_light = to_light.magnitude();
    if (d_light > 0)
    {
        sclk_in.light_dir[0] = to_light.x / d_light;
        sclk_in.light_dir[1] = to_light.y / d_light;
        sclk_in.light_dir[2] = to_light.z / d_light;
    }
    else
    {
        sclk_in.light_dir[0] = 0.0;
        sclk_in.light_dir[1] = 0.0;
        sclk_in.light_dir[2] = 1.0;
    }
    sclk_in.light_radius = sc_light_r;
    sclk_in.light_pos_rel[0] = to_light.x;
    sclk_in.light_pos_rel[1] = to_light.y;
    sclk_in.light_pos_rel[2] = to_light.z;

    sclk_in.num_casters = std::min(n_sc_casters, max_sunclock_casters);
    for (i = 0; i < sclk_in.num_casters; i++)
    {
        Point rel_caster = sc_casters[i].center - cel->location.local_position;
        sclk_in.casters[i].dx = rel_caster.x;
        sclk_in.casters[i].dy = rel_caster.y;
        sclk_in.casters[i].dz = rel_caster.z;
        sclk_in.casters[i].radius = sc_casters[i].radius;
    }

    gpu_rendered = queue_sunclock_gpu(sclk_in, dispcx, dispcy);

    if (!gpu_rendered)
    {
        for (y=dispcy; y>=-dispcy; y-=step)
        {
            dy = dispcy + y;
            lat = lat_from_y(y);
            if (fabs(lat) > half_pi) continue;

            for (x=-halfwid; x<halfwid; x+=step)
            {
                dx = dispcx + x;
                lon = lon_from_x(x);
                elevation = bump_map ? bump_map->elevation_at(lat, lon) : 0;
                land = Point::from_ra_dec(lon, lat, dwh ? 1 : (equatorial_radius + elevation), 0);

                if (dwh)
                {
                    land.x *= ((Moon*)cel)->width  * .5;
                    land.y *= ((Moon*)cel)->height * .5;
                    land.z *= ((Moon*)cel)->depth  * .5;
                    if (elevation) land.scale(land.magnitude()+elevation);          // TODO: This is a costly calculation - possible to streamline it?
                }
                else land.y *= obl;
                land = rotate3D(land, center, yaxis, -cel->timeofday());
                land = rotate3D(land, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);

                land += cel->location.local_position;
                // is_night was left alone on this branch, so a star's own sun clock read whatever the
                // previous pixel -- or, on the first pixel, the stack -- had put there, and then
                // blended the night map by it.
                if (self_luminous) { is_day = 1; is_night = 0; }
                else
                {
                    const Point radial = land - cel->location.local_position;
                    const double radius = radial.magnitude();
                    const TerrainVector axes = {sclk_in.body_axes[0], sclk_in.body_axes[1], sclk_in.body_axes[2]};
                    const auto dot_light = [&](const TerrainVector& vector)
                    {
                        Point point(vector[0], vector[1], vector[2]);
                        point = rotate3D(point, center, yaxis, -cel->timeofday());
                        point = rotate3D(point, center, cel->location.equatorial_plane.v, -cel->location.equatorial_plane.a);
                        return point.x * sclk_in.light_dir[0] + point.y * sclk_in.light_dir[1]
                            + point.z * sclk_in.light_dir[2];
                    };
                    const bool valid_axes = axes[0] > 0 && axes[1] > 0 && axes[2] > 0;
                    cos_theta = valid_axes ? dot_light(terrain_unit({-sin(lon) * cos(lat) / axes[0],
                        sin(lat) / axes[1], cos(lon) * cos(lat) / axes[2]})) : 0;
                    double surface_cosine = cos_theta, relative_height = 0;
                    #if sunclock_terrain_lighting
                    if (bump_map && bump_map->has_bump_data() && valid_axes)
                    {
                        const auto normal = terrain_normal(lon, lat, axes,
                            2 * _pi / std::max(1ul, bump_map->get_width()), _pi / std::max(1ul, bump_map->get_height()),
                            [&](double latitude, double longitude) { return bump_map->elevation_at_bilinear(latitude, longitude); });
                        surface_cosine = dot_light(normal);
                        relative_height = elevation / fmax(1.0, radius - elevation);
                    }
                    #endif
                    const double solar_sine = d_light > 0 ? std::min(1.0, sc_light_r / d_light) : 0;
                    is_day = std::cbrt(fmax(0.0, surface_cosine)) * terrain_solar_exposure(cos_theta, relative_height, solar_sine);
                    is_night = cos_theta <= 0 ? (1 - is_day) * terrain_night_light_ratio(surface_cosine, cos_theta) : 0;

                    // The eclipse itself, asked per point of the map rather than per world, which is
                    // the whole reason it comes out as a moving spot with a soft rim instead of a
                    // uniform dimming. Only the daylit side can lose anything: a shadow crossing the
                    // night side has nothing to take away.
                    if (n_sc_casters && is_day > 0)
                    {
                        double obsc = point_obscuration(land, sc_light_pos, sc_light_r,
                            sc_casters, n_sc_casters);
                        if (obsc > 0) is_day *= fmax(1.0 - obsc, sclk_umbra_floor);
                    }
                }

                if (map) rgb = map->color_at(lat, lon);
                else rgb = prgb;

                if (nmap && !sclk_in.thermal_vents)
                {
                    nrgb = nmap->color_at(lat, lon);
                }
                else
                {
                    nrgb.r = rgb.r * 0.20;
                    nrgb.g = rgb.g * 0.25;
                    nrgb.b = rgb.b * 0.29;
                }

                if (self_luminous)
                {
                    rgb.r *= is_day;
                    rgb.g *= is_day;
                    rgb.b *= is_day;
                }
                else
                {
                    rgb.r *= is_day * daylight.red;
                    rgb.g *= is_day * daylight.green;
                    rgb.b *= is_day * daylight.blue;
                }

                if (is_night)
                {
                    rgb.r = fmin(255, rgb.r + nrgb.r * is_night);
                    rgb.g = fmin(255, rgb.g + nrgb.g * is_night);
                    rgb.b = fmin(255, rgb.b + nrgb.b * is_night);
                }

                if (sclk_in.thermal_vents)
                {
                    const RGB3 glow = nmap->color_at(lat, lon);
                    rgb.r = std::max(rgb.r, glow.r);
                    rgb.g = std::max(rgb.g, glow.g);
                    rgb.b = std::max(rgb.b, glow.b);
                }

                ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(dx, dy), ImVec2(dx+step, dy+step),
                    IM_COL32(rgb.r, rgb.g, rgb.b, 255));
            }
        }
    }

}

static float view_title_top()
{
    return menu ? static_cast<float>(menu_ht) : 0.0f;
}

static const CelestialObject* view_title_object()
{
    if (view_mode == vm_system) return mycenobj;
    if (view_mode != vm_skymap && !is_surface_map_view(view_mode)) return nullptr;
    return cels && whereami >= 0 && whereami < ncelobjs ? cels[whereami] : nullptr;
}

float view_scene_offset()
{
    return view_title_object() ? view_title_top() : 0.0f;
}

void draw_view_title(float scene_offset)
{
    const auto* object = view_title_object();
    if (!object) return;
    const char* prefix = nullptr;
    switch (view_mode)
    {
        case vm_skymap: prefix = "sky map for "; break;
        case vm_sunclock: prefix = "sun clock for "; break;
        case vm_system: prefix = "system view for "; break;
        case vm_bumpmap: prefix = "bump map for "; break;
        case vm_thermal: prefix = "thermal map for "; break;
        default: return;
    }

    const std::string title = std::string(prefix) + object->name;
    const float top = view_title_top() - scene_offset;
    auto* draw = ImGui::GetBackgroundDrawList();
    const ImU32 background = whtbkgd ? IM_COL32_WHITE : IM_COL32_BLACK;
    const ImU32 foreground = whtbkgd ? IM_COL32_BLACK : IM_COL32_WHITE;
    if (view_mode == vm_system)
    {
        draw->AddRectFilled(ImVec2(0, top), ImVec2(ImGui::GetIO().DisplaySize.x, top + ImGui::GetFontSize() + 10), background);
    }
    else draw->AddText(ImVec2(6, top + 6), background, title.c_str());
    draw->AddText(ImVec2(5, top + 5), foreground, title.c_str());
}

static void draw_bump_map_surface(Map* map, float scene_offset)
{
    auto* draw = ImGui::GetBackgroundDrawList();
    if (!map || !map->has_bump_data())
    {
        draw->AddText(ImVec2(5, view_title_top() - scene_offset + 25), whtbkgd ? IM_COL32_BLACK : IM_COL32_WHITE, "No bump map available");
        return;
    }

    const auto key = std::make_pair(map, map->gen);
    static decltype(std::make_pair(map, map->gen)) cached_map{};
    static std::array<double, 2> range{};
    if (cached_map != key)
    {
        range = map->bump_elevation_range();
        cached_map = key;
    }

    SunClockGpuInput input{};
    input.sclk_scale = sclk_scale;
    input.azimuth = azimuth;
    input.altitude = altitude;
    input.zoom = zoom;
    input.bump_map_texture = gputex_bump_for(map, true);
    input.show_bump_map = true;
    input.scalar_palette = SurfaceScalarPalette::relief;
    input.bump_minimum = range[0];
    input.bump_span = range[1] - range[0];
    if (input.bump_map_texture && queue_sunclock_gpu(input, dispcx, dispcy)) return;

    constexpr int step = 2;
    for (int y = 0; y < dispcy * 2; y += step)
    {
        const double lat = lat_from_y(y + .5 - dispcy);
        if (fabs(lat) > half_pi) continue;
        for (int x = 0; x < dispcx * 2; x += step)
        {
            const double height = map->elevation_at_bilinear(lat, lon_from_x(x + .5 - dispcx));
            const double gray = input.bump_span > 0
                ? std::clamp((height - input.bump_minimum) / input.bump_span, 0.0, 1.0) : .5;
            const Color faux = Color::false_from_unity_range(gray);
            const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(faux.red, faux.green, faux.blue, 1));
            draw->AddRectFilled(ImVec2(x, y), ImVec2(x + step, y + step), color);
        }
    }
}

static void draw_thermal_map_surface(CelestialObject* body, float scene_offset)
{
    constexpr int width = 256, height = 128;
    static std::array<float, width * height> samples;
    static float coldest = 0, hottest = 0;
    static CelestialObject* cached_body = nullptr;
    static Map* cached_map = nullptr;
    static double sampled_time = 0, sampled_temperature = 0, sampled_flattening = 0;
    static unsigned int sampled_surface = 0, revision = 0;
    static std::chrono::steady_clock::time_point sampled_at;
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto cls = body->typeclass();
    const bool planetary = cls == class_planet || cls == class_moon;
    const auto* star = cls == class_star ? static_cast<Star*>(body) : nullptr;
    const double reference = star ? star->thermal_reference_temperature() : body->temperature;
    if (!planetary && (!star || !std::isfinite(reference) || reference <= 0))
    {
        draw->AddText(ImVec2(5, view_title_top() - scene_offset + 25), whtbkgd ? IM_COL32_BLACK : IM_COL32_WHITE, "No temperature estimate available");
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    Map* map = planetary ? body->surf_map : nullptr;
    const auto surface = map ? map->surface_revision() : 0;
    const bool new_map = cached_body != body || cached_map != map;
    const double flattening = star ? star->effective_oblateness() : 0;
    const bool climate_changed = sampled_temperature != reference || sampled_flattening != flattening
        || (planetary && (sampled_time != simnow || sampled_surface != surface));
    if (new_map || (climate_changed && now - sampled_at >= std::chrono::milliseconds(250)))
    {
        if (planetary) static_cast<Planet*>(body)->sample_current_local_temperatures(samples.data(), width, height);
        else
        {
            for (int row = 0; row < height; ++row)
            {
                const double cos_latitude = sin((row + .5) * _pi / height);
                const float temperature = Star::gravity_darkened_temperature(reference, flattening, cos_latitude * cos_latitude);
                std::fill_n(samples.data() + row * width, width, temperature);
            }
        }

        coldest = INFINITY;
        hottest = -INFINITY;
        for (float temperature : samples)
        {
            if (!std::isfinite(temperature)) continue;
            coldest = std::min(coldest, temperature);
            hottest = std::max(hottest, temperature);
        }
        if (std::isfinite(coldest))
        {
            for (float& temperature : samples)
                if (!std::isfinite(temperature)) temperature = coldest;
        }
        cached_body = body;
        cached_map = map;
        sampled_time = simnow;
        sampled_temperature = reference;
        sampled_flattening = flattening;
        sampled_surface = surface;
        sampled_at = now;
        ++revision;
    }
    if (!std::isfinite(coldest))
    {
        draw->AddText(ImVec2(5, view_title_top() - scene_offset + 25), whtbkgd ? IM_COL32_BLACK : IM_COL32_WHITE, "No temperature estimate available");
        return;
    }

    SunClockGpuInput input{};
    input.sclk_scale = sclk_scale;
    input.azimuth = azimuth;
    input.altitude = altitude;
    input.zoom = zoom;
    input.bump_map_texture = gputex_thermal_raster(samples.data(), width, height, revision);
    input.show_bump_map = true;
    input.scalar_palette = SurfaceScalarPalette::fire;
    input.bump_minimum = coldest;
    input.bump_span = hottest - coldest;
    if (star && input.bump_span < reference * .01)
    {
        // Preserve subtle differences on near-spherical stars without stretching them across the palette.
        input.bump_minimum = (coldest + hottest - reference * .01) * .5;
        input.bump_span = reference * .01;
    }
    if (!input.bump_map_texture || !queue_sunclock_gpu(input, dispcx, dispcy))
    {
        constexpr int step = 4;
        for (int y = 0; y < dispcy * 2; y += step)
        {
            const double lat = lat_from_y(y + step * .5 - dispcy);
            if (fabs(lat) > half_pi) continue;
            const double row = std::clamp((half_pi - lat) * height / _pi - .5, 0.0, double(height - 1));
            const int north = static_cast<int>(row), south = std::min(north + 1, height - 1);
            for (int x = 0; x < dispcx * 2; x += step)
            {
                const double lon = lon_from_x(x + step * .5 - dispcx);
                const double column = (lon / (2 * _pi) + .5) * width - .5;
                const int left = static_cast<int>(std::floor(column));
                const int west = (left % width + width) % width, east = (west + 1) % width;
                const double fraction = column - left;
                const double upper = samples[north * width + west] * (1 - fraction) + samples[north * width + east] * fraction;
                const double lower = samples[south * width + west] * (1 - fraction) + samples[south * width + east] * fraction;
                const double temperature = upper + (lower - upper) * (row - north);
                const double value = input.bump_span > 0 ? (temperature - input.bump_minimum) / input.bump_span : .5;
                const Color rgb = Color::fire_from_unity_range(value);
                draw->AddRectFilled(ImVec2(x, y), ImVec2(x + step, y + step),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(rgb.red, rgb.green, rgb.blue, 1)));
            }
        }
    }

    const auto range = (star ? "Estimated photosphere  " : "") + std::to_string(std::lround(coldest))
        + " to " + std::to_string(std::lround(hottest)) + " K";
    const float top = view_title_top() - scene_offset;
    draw->AddText(ImVec2(306, top+6), IM_COL32_BLACK, range.c_str());
    draw->AddText(ImVec2(305, top+5), IM_COL32_WHITE, range.c_str());
}

ViewMode last_vmode = vm_spaceship;
void draw_sunclock(float scene_offset)
{
    if (whereami < 0 || whereami >= ncelobjs || !cels[whereami]) return;

    if (last_vmode != view_mode)
    {
        for (int i = 0; cels[i]; ++i) cels[i]->drawnx = cels[i]->drawny = -1e9;
    }

    CelestialObject* cel = cels[whereami];
    if (!cel->nlocales) cel->read_locales("locales.json");
    if (view_mode != vm_thermal || cel->typeclass() != class_star) spawn_texture_load(cel);
    sclk_scale = half_pi / std::max(1, static_cast<int>(dispcx / 2)) / zoom;

    if (view_mode == vm_bumpmap || view_mode == vm_thermal)
    {
        if (view_mode == vm_bumpmap) draw_bump_map_surface(cel->surf_map, scene_offset);
        else draw_thermal_map_surface(cel, scene_offset);
    }
    else
    {
        const auto cls = cel->typeclass();
        if (cls == class_planet || cls == class_moon)
            static_cast<Planet*>(cel)->update_surface_phase(viewer_lat, viewer_lon);
        draw_sunclock_surface(cel);
    }

    int i, dx, dy;
    if (selected_locale)
    {
        dx = dispcx + fmod(selected_locale->lon * fiftyseventh - azimuth , _pi*2) / sclk_scale;
        dy = dispcy - fmod(selected_locale->lat * fiftyseventh - altitude, _pi*2) / sclk_scale;
        while (dx < 0) dx += dispcx*2;
        while (dx >= dispcx*2) dx -= dispcx*2;
        while (dy < 0) dy += dispcy*2;
        while (dy >= dispcy*2) dy -= dispcy*2;

        ImGui::GetBackgroundDrawList()->AddLine(ImVec2(dx,0), ImVec2(dx,dy-ln_spc), global_style.selected_color);
        ImGui::GetBackgroundDrawList()->AddLine(ImVec2(0,dy), ImVec2(dx-ln_spc,dy), global_style.selected_color);
        ImGui::GetBackgroundDrawList()->AddLine(ImVec2(dx,dy+ln_spc), ImVec2(dx,dispcy*2), global_style.selected_color);
        ImGui::GetBackgroundDrawList()->AddLine(ImVec2(dx+ln_spc,dy), ImVec2(dispcx*2,dy), global_style.selected_color);
        ImGui::GetBackgroundDrawList()->AddCircle(ImVec2(dx,dy), circ_sz, global_style.selected_color, 0, 2);
    }

    if (show_sats && first_sat >= 0) for (i=first_sat; i<ncelobjs; i++)
    {
        if (cels[i] && cels[i]->typeclass() == class_satellite && cels[i]->orbit && cels[i]->orbit->center == cel)
        {
            sc_draw_object(cels[i], cel);
        }
    }

    if (view_mode != vm_sunclock) return;

    // Subsolar point
    CelestialObject *sun = cel->get_light_center();
    if (sun && sun != cel)
    {
        sc_draw_object(sun, cel);
    }

    // Substellar point of host star, if different from light center
    CelestialObject *host = cel->cenobj;
    if (host && host != sun)
    {
        sc_draw_object(host, cel);
    }

    // Additional bright stellar sources have their own substellar points.
    for (int index : frame_object_candidates())
    {
        CelestialObject* companion = cels[index];
        if (!companion || companion->deleted || companion == cel || companion == sun || companion == host
            || companion->typeclass() != class_star) continue;
        if (companion->viewer_magnitude(cel->location) < -10) sc_draw_object(companion, cel);
    }

    // Sublunar point
    if (cel->type != star) for (i=cel->seqno+1; cels[i]; i++)
    {
        if (cels[i]->deleted) continue;
        if (!cels[i]->orbit) continue;
        if (cels[i]->type == star) continue;
        if (cels[i]->type == artificial) continue;
        if (cels[i]->orbit->center != cel) continue;
        if (cels[i]->typeclass() == class_moon && !((Moon*)cels[i])->major_moon) continue;
        sc_draw_object(cels[i], cel);
    }

    // Subplanetary point if on a moon
    CelestialObject *planet = cel->orbit ? cel->orbit->center : nullptr;
    if (planet && planet != sun)
    {
        // NOTICE: If you reenable clouds on the little tiny planet icon,
        // then you must modify alienorum.cpp to set earth_clouds_shown = true
        // when in sun clock mode of a moon of cels[iamhome].
        bool ltmpsc = show_clouds;
        show_clouds = false;
        sc_draw_object(planet, cel);
        show_clouds = ltmpsc;
    }
}

#define hznodes 8192
bool draw_marker[hznodes];
double hz_dx[hznodes], hz_dy[hznodes];
namespace
{
    struct BackgroundHorizonPose
    {
        CelestialObject* world = nullptr;
        Map* map = nullptr;
        unsigned int generation = 0;
        int index = -1, type = -1;
        std::array<double, 12> values = {};
        bool operator==(const BackgroundHorizonPose& other) const
        {
            return world == other.world && map == other.map && generation == other.generation
                && index == other.index && type == other.type && values == other.values;
        }
    };
    BackgroundHorizonPose background_horizon_pose;
    int background_horizon_frame = -1;
    uint64_t background_horizon_revision = 0;
    BackgroundHorizonPose background_pose(CelestialObject* body, double radius, double lift)
    {
        return {body, body->surf_map, body->surf_map ? body->surf_map->gen : 0u, whereami, body->type,
            {viewer_lat, viewer_lon, azimuth, altitude, zoom, dispcx, dispcy,
                fmax(.01, viewer_eye_height), radius, lift, shore_displacement, body->oblateness}};
    }
}
float horizon_background_clip_y()
{
    const float height = dispcy * 2;
    if (!performance_enabled(67) || horizon_background_cpu_reference || view_mode != vm_horizon || whereami < 0 || whereami >= ncelobjs
        || !show_terrain || dragging || background_horizon_frame != ImGui::GetFrameCount()) return height;
    CelestialObject* body = cels[whereami];
    if (!body || body->deleted || uses_gaseous_map(body->type) || body->type == lavaworld
        || (body->typeclass() != class_planet && body->typeclass() != class_moon)) return height;
    auto* planet = static_cast<Planet*>(body);
    Map* map = body->surf_map;
    if (!map || !map->gen || !map->is_complete() || generating_fic_texture) return height;
    // The reference-sphere silhouette cannot clip sky in a mapped depression.
    if (has_mapped_horizon(body)) return height;
    double radius = body->get_equatorial_radius();
    if (!(radius > 0)) radius = body->volumetric_mean_radius;
    if (!(radius > 0)) return height;
    const double lift = planet->atmospheric_horizon_lift();
    if (!(background_pose(body, radius, lift) == background_horizon_pose)) return height;
    SurfaceBiomes field(static_cast<uint32_t>(whereami));
    SurfaceSampler surface(planet, map, field, radius, shore_displacement);
    if (!surface.has_biomes() || surface.ocean_world()) return height;
    static uint64_t saved_revision = 0;
    static float saved_bottom = 0;
    if (saved_revision != background_horizon_revision)
    {
        saved_bottom = opaque_background_bottom(hz_dx, hz_dy, hznodes, static_cast<int>(dispcx * 2),
            static_cast<int>(height), radius, fmax(.01, viewer_eye_height), lift, altitude, zoom * dispcx);
        saved_revision = background_horizon_revision;
    }
    return saved_bottom;
}
static double horizon_noise_value(PerlinNoise &noise, double x, double y, double z, int octaves)
{
    double total = 0, amplitude = 1, frequency = 1, weight = 0;
    for (int octave = 0; octave < octaves; ++octave)
    {
        total += noise.noise(x * frequency, y * frequency, z * frequency) * amplitude;
        weight += amplitude;
        amplitude *= .8559;
        frequency *= 1.29;
    }
    return total / weight;
}

void find_horizon()
{
    background_horizon_frame = -1;
    ++background_horizon_revision;
    hz_y = dispcy*29;
    // whereami >= 0, not just view_mode: nothing keeps the two in step. process_key_cmd_char()
    // sets whereami to -1 on 'w' (warp) and on '+' from a standing start, neither of which
    // touches view_mode -- so warping away while standing on a surface leaves horizon mode with
    // no world under it, and cels[-1] is read before any null check can help.
    if (view_mode == vm_horizon && whereami >= 0)
    {
        int j;
        CelestialObject *cel = cels[whereami];
        spawn_texture_load(cel);

        const ReferenceHorizon reference = reference_horizon(cel);
        const double net_horizon_angle = reference.elevation();

        Point pthz = rotate3D(zaxis, center, xaxis, -net_horizon_angle);
        // std::cout << "pthz=" << pthz << std::endl;

        double theta = 0, step = _pi*2/hznodes;
        for (j = 0; j < hznodes; j++)
        {
            draw_marker[j] = false;
            Point pt = rotate3D(pthz, center, yaxis, theta);

            Cartesian2D horizon = Cartesian2D(pt, azimuth, altitude, zoom);
            hz_dx[j] = horizon.x * dispcx + dispcx;
            hz_dy[j] = horizon.y * dispcx + dispcy;
            if (hz_dx[j] < -1e4) draw_marker[j] = false;
            // else if (hz_dy[j] < 0) hz_dy[j] = 0;
            else draw_marker[j] = (hz_dx[j] >= 0 && hz_dx[j] < dispcx*2);
            // if (draw_marker[j]) std::cout << "pt=" << pt << std::endl;
            if (draw_marker[j] && hz_y > dispcy*2) hz_y = fmax(hz_y, hz_dy[j]);
            theta += step;
        }
        background_horizon_pose = background_pose(cel, reference.radius, reference.lift);
        background_horizon_frame = ImGui::GetFrameCount();
    }
}

struct GlintSource
{
    double screen_x;
    double elev;
    double low_factor;
    double intensity;
    double r;
    double g;
    double b;
};

static Color water_light_color(CelestialObject* object)
{
    using Key = std::tuple<int, double, double, double, double, double, double>;
    struct Entry
    {
        Key key;
        Color color;
    };
    static std::unordered_map<CelestialObject*, Entry> colors;
    const auto cls = object->typeclass();
    const bool cache = performance_enabled(50) && !water_cpu_reference
        && !(cls == class_star && (static_cast<Star*>(object)->is_white_dwarf()
            || static_cast<Star*>(object)->is_mira_variable() || is_m_color_source(static_cast<Star*>(object))));
    Key key;
    if (cache)
    {
        key = {cls, object->BV_color, global_brightness, bv_correction, planet_bv_correction,
            object->temperature, object->VR_color};
        const auto found = colors.find(object);
        if (found != colors.end() && found->second.key == key) return found->second.color;
    }
    ++water_stats.color_misses;
    const Color original = cls == class_star
        ? Color::color_from_star(0, static_cast<Star*>(object), object->BV_color)
        : Color::color_from_magnitude_indices(0, object->BV_color + planet_bv_correction);
    const double maximum = fmax(original.red, fmax(original.green, original.blue));
    Color color(maximum > 0 ? original.red / maximum : 1,
        maximum > 0 ? original.green / maximum : 1, maximum > 0 ? original.blue / maximum : 1);
    if (cache)
    {
        if (colors.size() >= 64) colors.clear();
        colors[object] = {key, color};
    }
    return color;
}

struct SceneryShadowLight
{
    double elevation, azimuth, flux;
    std::array<double, 3> color;
};

static std::vector<SceneryShadowLight> scenery_shadow_lights(CelestialObject* world, CelestialObject* primary)
{
    std::vector<SceneryShadowLight> lights;
    const auto append = [&](CelestialObject* source, double magnitude)
    {
        if (!source || source == world || source->deleted || !std::isfinite(magnitude)) return;
        const double elevation = source->Decl_as_radians(here);
        if (!(elevation > .02)) return;
        const double flux = pow(magnbase, -magnitude) * (1 - eclipse_obscuration(source));
        if (!(flux > 0) || !std::isfinite(flux)) return;
        const Point horizontal = rotate3D(to_viewer_plane(source->tmprel), center, yaxis, -azimuth_correction);
        Color color;
        auto* star = source->typeclass() == class_star ? static_cast<Star*>(source) : nullptr;
        if (star && !star->is_white_dwarf() && !star->is_mira_variable()
            && !is_m_color_source(star) && !brown_color_source(star, color))
        {
            // Use the photometric hue for the light removed by a shadow.
            color = Color::color_from_magnitude_indices(0, star->BV_color,
                star->VR_color != 0 ? star->VR_color : star->BV_color);
        }
        else
        {
            color = water_light_color(source);
        }
        const double luminance = color.luminance();
        if (!(luminance > 0)) return;
        lights.push_back({elevation, atan2(horizontal.x, horizontal.z), flux,
            {color.red / luminance, color.green / luminance, color.blue / luminance}});
    };
    if (primary) append(primary, primary->viewer_magnitude(here));
    for (int index : frame_bright_candidates())
    {
        CelestialObject* source = cels[index];
        if (!source || source == primary || source == world || source->deleted || !vmag_cache) continue;
        const auto cls = source->typeclass();
        if (cls != class_star && cls != class_planet && cls != class_moon) continue;
        if (vmag_cache[index] < -1.5) append(source, vmag_cache[index]);
    }
    std::stable_sort(lights.begin(), lights.end(), [](const auto& a, const auto& b) { return a.flux > b.flux; });
    if (lights.size() > 8) lights.resize(8);
    return lights;
}

static void begin_scenery_shadow_blend(const ImDrawList*, const ImDrawCmd*)
{
    // RGB stores blocked light; multiply the terrain by its remaining light.
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_COLOR);
}

static void end_scenery_shadow_blend(const ImDrawList*, const ImDrawCmd*)
{
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

#if planetary_rain
static CloudRainCover overhead_rain_cover;
static CloudIllumination overhead_cloud_lighting;
static Planet* overhead_cloud_world = nullptr;
static int overhead_cloud_frame = -1;
double norm_cloud, min_rain_intensity = 0.0, max_rain_intensity = 0;
double rain_intensity = 0, rainint_lat = -1e3, rainint_lon = -1e5, drainint;
static void draw_planetary_rain(Planet *p)
{
    const auto precipitation_start = std::chrono::steady_clock::now();
    if (!p)
    {
        return;
    }

    // Must have water.
    if (p->has_water < 0.05)
    {
        return;
    }

    if (uses_gaseous_map(p->type) || p->type == lavaworld) return;
    // Clouds must be enabled and complete cloud map available
    if (!show_clouds || !p->cloud_map || !p->cloud_map->is_complete())
    {
        return;
    }

    if (!overhead_rain_cover.permits_rain() || overhead_cloud_world != p
        || overhead_cloud_frame != ImGui::GetFrameCount())
    {
        return;
    }

    // Candidate criteria: temperate planet with suitable atmospheric pressure
    double p_surf = observer_pressure(p);
    if (p_surf < 611.0 || p_surf > 21800000.0)
    {
        return;
    }

    // Sample local cloudiness at viewer location
    RGB3 c_rgb = p->cloud_map->color_at(viewer_lat, viewer_lon);
    double local_cloudiness = std::clamp(c_rgb.luminance() / 255.0, 0.0, 1.0);
    if (p->overcast)
    {
        local_cloudiness = 1.0;
    }

    // Only show rain when local cloudiness is above the threshold amount
    if (local_cloudiness < rain_cloudiness_threshold)
    {
        return;
    }

    // Reevaluate local conditions while walking, as latitude, altitude, and daylight change.
    const double local_temperature = p->surface_temperature_at(viewer_lat, viewer_lon);
    if (!std::isfinite(local_temperature) || local_temperature <= 0 || local_temperature >= 647) return;
    const double snow_fraction = precipitation_snow_fraction(local_temperature);

    const double inverse_boil = 1.0 / (water_freezing + 100.0)
        - (8.314 / 40660.0) * std::log(p_surf / 1.0e5);
    const double boiling_temp = inverse_boil > 0 ? std::min(647.096, 1.0 / inverse_boil) : 647.096;
    if (local_temperature > .9 * boiling_temp) return;

    if (fabs(rainint_lat - viewer_lat) > 1e-5 || fabs(rainint_lon - viewer_lon) > 1e-5)
    {
        // Normalize cloudiness above threshold into [0, 1]
        norm_cloud = std::clamp((local_cloudiness - rain_cloudiness_threshold) / (1.0 - rain_cloudiness_threshold), 0.0, 1.0);

        // Calculate maximum rain intensity (minimum will always be zero) for the local cloudiness:
        // If the sky is white (moderate clouds), max intensity is light drizzle (~0.25).
        // If the clouds are so thick that the sky is gray, max intensity reaches 1.0 (downpour).
        max_rain_intensity = std::clamp(0.25 * norm_cloud + 0.75 * pow(norm_cloud, 2.5), 0.0, 1.0) * RAIN_MULTIPLIER;

        // Choose a random value within that range [min_rain_intensity, max_rain_intensity]:
        // Continuous 3D fractal noise on the sphere + slow weather drift so weather
        // is spatially distributed and temporally continuous without frame-to-frame flicker.
        double clat = cos(viewer_lat);
        double nx = clat * cos(viewer_lon);
        double ny = sin(viewer_lat);
        double nz = clat * sin(viewer_lon);
        double t_weather = ImGui::GetTime() * 0.005;
        double weather_sample = fBm(nx * 6.0 + 23.4 + t_weather, ny * 6.0 + 51.2, nz * 6.0 + 87.6 + t_weather * 0.6, 3, 2.0, 0.5);
        double rand_val = std::clamp((weather_sample - 0.15) / 0.70, 0.0, 1.0);

        rain_intensity = min_rain_intensity + rand_val * (max_rain_intensity - min_rain_intensity);
        drainint = frand(-0.01, 0.01);

        rainint_lat = viewer_lat;
        rainint_lon = viewer_lon;
    }
    else
    {
        bool too_low = (rain_intensity < 0.25 * max_rain_intensity);
        drainint += frand(too_low ? 0 : -0.01, 0.03) * frand(0.001, 1);
        rain_intensity *= (1.0 + drainint);
        if (too_low) rain_intensity += 0.1;

        // std::cout << "Rain intensity " << rain_intensity << " + " << drainint << std::endl;

        if (rain_intensity > max_rain_intensity)
        {
            drainint = -fabs(drainint);
            rain_intensity = max_rain_intensity;
        }

        drainint *= 0.9999;
    }
    if (rain_intensity <= 0.005)
    {
        return;
    }

    // Render rain particle simulation
    double t_rain = ImGui::GetTime();
    double h_eye = fmax(0.01, viewer_eye_height);
    uint32_t rain_seed = (uint32_t)(whereami * 1013904223u + 0x4f2d7);
    int num_particles = (int)(60 + rain_intensity * 460);
    num_particles = std::clamp(num_particles, 60, 2400);
    precipitation_stats.particles = num_particles;

    double is_day = fmin(1.0, luminous_flux * 2.5e-11 + starlight);
    int r_c = (int)(180 * is_day + 40 * (1.0 - is_day));
    int g_c = (int)(205 * is_day + 48 * (1.0 - is_day));
    int b_c = (int)(230 * is_day + 60 * (1.0 - is_day));

    const auto snow_light = cumulus_top_color(overhead_cloud_lighting);
    const ImU32 snow_rgb = IM_COL32(255 * snow_light[0],
        255 * snow_light[1], 255 * snow_light[2], 255);
    const PressureHaze snow_haze = snow_fraction > 0 ? surface_pressure_haze(p) : PressureHaze{};

    // Precompute camera orientation matrix for linear world-to-camera rotation
    double cos_az = cos(azimuth);
    double sin_az = sin(azimuth);
    double cos_alt = cos(altitude);
    double sin_alt = sin(altitude);

    const double span_h = 32.0;
    const double radius_h = 34.0;
    double y_ground = -h_eye;

    // Atmospheric wind drift
    double wind_speed_x = (0.60 + 0.30 * sin(t_rain * 0.22));
    double streak_base_dt = 0.018 + 0.008 * fmin(1.0, rain_intensity * 0.1);

    static PrecipitationCache particle_cache;
    const auto* cached = snow_cpu_reference ? nullptr : &particle_cache.get(rain_seed, num_particles);
    static const SnowflakeMesh flake_mesh;
    const double sin_drift_x = sin(t_rain * .8), cos_drift_x = cos(t_rain * .8);
    const double sin_drift_z = sin(t_rain * .6), cos_drift_z = cos(t_rain * .6);
    for (int pi = 0; pi < num_particles; pi++)
    {
        PrecipitationParticle reference;
        if (!cached) reference = precipitation_particle(rain_seed, pi, false);
        const auto& particle = cached ? (*cached)[pi] : reference;
        const double u0 = particle.u0, u1 = particle.u1, u2 = particle.u2, u3 = particle.u3;
        const bool snow = particle.phase < snow_fraction;
        const double fall_speed = snow ? .7 + 1.2 * u2 : 8.5 + 9.5 * u2;

        // Vertical wrapping
        double cur_y = y_ground + fmod(u3 * span_h - t_rain * fall_speed - y_ground, span_h);
        while (cur_y < y_ground)
        {
            cur_y += span_h;
        }
        while (cur_y >= y_ground + span_h)
        {
            cur_y -= span_h;
        }

        // Particle world position
        double xw_drift = wind_speed_x * (cur_y - y_ground) * 0.10;
        double xw = particle.x + xw_drift;
        double zw = particle.z;
        if (snow)
        {
            const double drift_x = snow_cpu_reference ? sin(t_rain * .8 + u0 * 2 * _pi)
                : sin_drift_x * particle.cos0 + cos_drift_x * particle.sin0;
            const double drift_z = snow_cpu_reference ? cos(t_rain * .6 + u1 * 2 * _pi)
                : cos_drift_z * particle.cos1 - sin_drift_z * particle.sin1;
            xw += drift_x * (.2 + .3 * u2);
            zw += drift_z * .25;
        }
        double yw = cur_y;

        // Transform head to camera coordinates
        double x1_head = xw * cos_az - zw * sin_az;
        double z1_head = xw * sin_az + zw * cos_az;
        double xc_head = x1_head;
        double yc_head = yw * cos_alt - z1_head * sin_alt;
        double zc_head = yw * sin_alt + z1_head * cos_alt;

        // Clip if behind near plane
        if (zc_head <= 0.16)
        {
            continue;
        }

        double sx_head = (xc_head / zc_head) * zoom * dispcx + dispcx;
        double sy_head = (-yc_head / zc_head) * zoom * dispcx + dispcy;

        if (snow)
        {
            if (sx_head < -4 || sx_head > dispcx * 2 + 4 || sy_head < -4 || sy_head > dispcy * 2 + 4) continue;
            const double fade = std::max(.12, 1 - zc_head / radius_h);
            const int alpha = std::clamp(int((90 + 100 * u0) * fade), 12, 190);
            const ImU32 color = pressure_haze_color(snow_haze,
                (snow_rgb & ~IM_COL32_A_MASK) | (ImU32(alpha) << IM_COL32_A_SHIFT),
                sqrt(xw * xw + yw * yw + zw * zw));
            const float radius = std::clamp(float(.055 * zoom * dispcx / zc_head), .65f, 2.8f);
            auto* draw = ImGui::GetBackgroundDrawList();
            ++precipitation_stats.flakes;
            if (snow_cpu_reference) draw->AddCircleFilled(ImVec2(sx_head, sy_head), radius, color, 6);
            else flake_mesh.draw(draw, ImVec2(sx_head, sy_head), radius, color);
            continue;
        }

        // Particle streak tail: straight line along 3D velocity vector
        double streak_dt = streak_base_dt;
        double xw_tail = xw - wind_speed_x * streak_dt * 0.7;
        double yw_tail = yw + fall_speed * streak_dt;
        double zw_tail = zw;

        double x1_tail = xw_tail * cos_az - zw_tail * sin_az;
        double z1_tail = xw_tail * sin_az + zw_tail * cos_az;
        double xc_tail = x1_tail;
        double yc_tail = yw_tail * cos_alt - z1_tail * sin_alt;
        double zc_tail = yw_tail * sin_alt + z1_tail * cos_alt;

        if (zc_tail <= 0.10)
        {
            continue;
        }

        double sx_tail = (xc_tail / zc_tail) * zoom * dispcx + dispcx;
        double sy_tail = (-yc_tail / zc_tail) * zoom * dispcx + dispcy;

        // Screen boundary culling
        if ((sx_head < -40.0 && sx_tail < -40.0) ||
            (sx_head > dispcx * 2.0 + 40.0 && sx_tail > dispcx * 2.0 + 40.0) ||
            (sy_head < -40.0 && sy_tail < -40.0) ||
            (sy_head > dispcy * 2.0 + 40.0 && sy_tail > dispcy * 2.0 + 40.0))
        {
            continue;
        }

        // Distance attenuation
        double dist_fade = fmax(0.12, 1.0 - zc_head / radius_h);
        int a_c = (int)std::clamp((42.0 + 75.0 * u0) * dist_fade, 12.0, 160.0);
        float line_w = (float)std::clamp(0.85 / (zc_head * 0.28), 0.6, 2.0);

        ImU32 pcol = IM_COL32(r_c, g_c, b_c, a_c);
        ImVec2 p_head((float)sx_head, (float)sy_head);
        ImVec2 p_tail((float)sx_tail, (float)sy_tail);

        ImGui::GetBackgroundDrawList()->AddLine(p_tail, p_head, pcol, line_w);
        ++precipitation_stats.rain_streaks;

        // Ground impact splash ripple
        if (cur_y < y_ground + 0.28)
        {
            float splash_prog = (float)((cur_y - y_ground) / 0.28);
            float splash_r = (float)fmax(0.6, fmin(3.5, 1.6 / (zc_head * 0.32)));
            int splash_alpha = (int)(std::clamp(130.0 * (1.0f - splash_prog) * dist_fade, 0.0, 130.0));
            if (splash_alpha > 5)
            {
                ImU32 splash_col = IM_COL32(r_c, g_c, b_c, splash_alpha);
                ImVec2 splash_radii(splash_r, splash_r * 0.35f);
                ImGui::GetBackgroundDrawList()->AddEllipse(p_head, splash_radii, splash_col, 8, 1.0f);
            }
        }
    }

    // Subtle precipitation mist / haze near horizon during heavier rain
    if (rain_intensity > 0.15)
    {
        float haze_y0 = fmax(0.0f, (float)(hz_y - 40.0));
        float haze_y1 = fmin((float)(dispcy * 2.0), (float)(hz_y + 80.0));
        if (haze_y1 > haze_y0)
        {
            int haze_alpha = (int)(26.0 * (rain_intensity - 0.15) / 0.85);
            ImU32 haze_col = IM_COL32(
                r_c * (1 - snow_fraction) + 255 * snow_light[0] * snow_fraction,
                g_c * (1 - snow_fraction) + 255 * snow_light[1] * snow_fraction,
                b_c * (1 - snow_fraction) + 255 * snow_light[2] * snow_fraction, haze_alpha);
            ImGui::GetBackgroundDrawList()->AddRectFilled(
                ImVec2(0, haze_y0), ImVec2((float)(dispcx * 2.0), haze_y1), haze_col);
        }
    }
    precipitation_stats.cpu_milliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - precipitation_start).count();
}
#endif

void draw_local_rings()
{
    if (view_mode != vm_horizon || whereami < 0 || !cels[whereami])
    {
        return;
    }

    CelestialObject *cel = cels[whereami];
    const cel_obj_class cls = cel->typeclass();
    if ((cls == class_planet || cls == class_moon) && ((Planet*)cel)->ring_radius)
    {
        // Clouds and terrain are drawn afterward to obscure the local rings.
        draw_ring_gpu(cel);
    }
}

static HorizonQuality horizon_quality;
static std::tuple<const CelestialObject*, double, double, double, double, double, double> horizon_pose;
static ImGuiContext* horizon_pose_context = nullptr;
static int horizon_pose_frame = -1;
static bool horizon_pose_moving = false;

void update_horizon_quality(double frame_seconds)
{
    horizon_quality.observe(frame_seconds);
    if (!(frame_seconds > 0)) horizon_pose_frame = -1;
}

static bool horizon_camera_moving(const CelestialObject* cel)
{
    const auto pose = std::make_tuple(cel, viewer_lat, viewer_lon, viewer_eye_height, azimuth, altitude, zoom);
    const int frame = ImGui::GetFrameCount();
    ImGuiContext* const context = ImGui::GetCurrentContext();
    if (horizon_pose_context == context && horizon_pose_frame == frame && horizon_pose == pose)
        return horizon_pose_moving;
    horizon_pose_moving = horizon_pose_context == context && horizon_pose_frame == frame - 1
        && std::get<0>(horizon_pose) == cel && horizon_pose != pose;
    horizon_pose = pose;
    horizon_pose_context = context;
    horizon_pose_frame = frame;
    return horizon_pose_moving;
}

double shading_now = 0;
void draw_horizon()
{
    precipitation_stats = {};
    struct PreparationTimer
    {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ~PreparationTimer()
        {
            precipitation_stats.horizon_cpu_milliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
        }
    } preparation_timer;
    scenery_shadow_stats = {};
    if (performance_enabled(36)) surface_prefetch.clear();
    local_surface_tile_active = false;
    scenery_projection_hits = 0;
    clipped_plant_trunks = 0;
    water_stats = {};
    terrain_lod_stats = {};
    // Horizon
    // TODO: Generate a fictitious skyline.
    // See find_horizon() for why the whereami test has to be here as well as the view_mode one.
    if (view_mode == vm_horizon && whereami >= 0)
    {
        int i, j, j1, l;
        const bool walking_input = ImGui::IsKeyDown(ImGuiKey_Home) || ImGui::IsKeyDown(ImGuiKey_End);
        CelestialObject *cel = cels[whereami];
        if (!cel) return;
        const bool camera_moving = horizon_camera_moving(cel);
        cel_obj_class cls = cel->typeclass();
        Planet *p = (cls == class_planet || cls == class_moon) ? (Planet*)cel : nullptr;
        spawn_texture_load(cel);
        bool gaseous = uses_gaseous_map(cel->type);

        const PressureHaze haze = surface_pressure_haze(p);
        draw_pressure_haze_sky(p, haze);

        const bool airless_solid = p && uses_rocky_map(cel->type) && p->get_surface_pressure() < 150;
        const double instellation = p ? p->mean_instellation() : 1.0;
        const double instellation_scale = airless_solid
            ? (std::isfinite(instellation) && instellation > 0 ? instellation : 1.0)
            : std::clamp(sqrt(instellation), .01, 1.0);
        const auto adapted_daylight = [airless_solid](double direct, double ambient, double scale)
        {
            if (airless_solid) return fmin(1, direct * 2.5e-11 / scale + ambient * 2.5e-11 + starlight);
            return fmin(1, ((direct + ambient) * 2.5e-11 + starlight) / scale);
        };

        auto* light_source = cel->get_light_center();
        const Color source_color = Color::reflected_daylight(light_source);
        const std::array<double, 3> source_tint = {source_color.red, source_color.green, source_color.blue};
        const bool airless_moon = airless_solid && cls == class_moon;
        const std::array<double, 3> surface_exposure = airless_solid
            ? (airless_moon && p->has_real_maps ? std::array<double, 3>{.57, .54, .50} : std::array<double, 3>{.54, .54, .54})
            : std::array<double, 3>{1, 1, 1};
        const std::array<double, 3> terrain_tint = {source_tint[0] * surface_exposure[0],
            source_tint[1] * surface_exposure[1], source_tint[2] * surface_exposure[2]};

        const auto incident_tint = cel->type == lavaworld
            ? std::array<double, 3>{1, 1, 1} : haze.illumination_tint(source_tint);
        const auto lit_scenery_color = [&](double red, double green, double blue, int alpha)
        {
            return IM_COL32(red * incident_tint[0], green * incident_tint[1],
                blue * incident_tint[2], alpha);
        };

        Map *map = gaseous ? cel->cloud_map : cel->surf_map;
        double surface_radius = cel->get_equatorial_radius();
        if (surface_radius <= 0)
        {
            surface_radius = cel->volumetric_mean_radius;
        }
        if (surface_radius <= 0)
        {
            surface_radius = earth_radius;
        }
        static SurfaceBiomes biome_field;
        biome_field.set_world(static_cast<uint32_t>(whereami));
        if (p) p->update_surface_phase(viewer_lat, viewer_lon);
        SurfaceSampler surface(p, map, biome_field, surface_radius, shore_displacement);
        if (horizon_fast_path(204)) surface.capture_life_rules();
        surface.use_measured_shore(viewer_lat, viewer_lon);
        const bool water_favorable = surface.water_favorable();
        const bool surface_biomes = surface.has_biomes();
        const double biome_angle = SurfaceBiomes::angular_bound(surface_radius, shore_displacement);
        const auto surface_sample = [&](double latitude, double longitude)
        {
            if (airless_moon && map && map->procedurally_generated && map->is_complete())
                return map->color_at_bilinear(latitude, longitude);
            return surface.color_at(latitude, longitude);
        };
        RGB3 rgb = surface_sample(viewer_lat, viewer_lon);
        const RGB3 distant_ground_rgb = rgb;
        const bool ocean_world = surface.ocean_world();
        const bool surface_water = surface.has_surface_water();
        const auto material_key = std::make_tuple(surface_biomes, surface_water, surface.has_measured_shore(), surface.basin_elevation(),
            surface_water && surface.surface_life_allowed(), surface_water ? p->vegetation_r : 0,
            surface_water ? p->vegetation_g : 0, surface_water ? p->vegetation_b : 0);
        const bool paint_biomes = surface_water || (surface_biomes && cel->type != lavaworld);
        const bool veiled_uniform_ground = haze.active() && !paint_biomes && map && map->is_complete()
            && !(horizon_distant_terrain && show_terrain && !gaseous && !ocean_world && map->has_bump_data());
        const auto skyline_elevation = [&](double latitude, double longitude)
        {
            return surface.skyline_elevation(latitude, longitude);
        };
        // Replace the primary source's direct contribution while retaining twilight
        // and light from other objects in the observer's flux.
        Point terrain_light;
        double direct_flux = 0, ambient_flux = luminous_flux, solar_sine = 0, observer_sunlight = 0;
        const bool bump_lighting = show_terrain && !gaseous && !ocean_world && map
            && map->is_complete() && map->has_bump_data() && light_source && light_source != cel;
        if ((bump_lighting || airless_solid) && light_source && light_source != cel)
        {
            const Point to_light = light_source->location.local_position - cel->location.local_position;
            const double light_distance = to_light.magnitude();
            const double magnitude = light_source->viewer_magnitude(here);
            if (light_distance > 0 && (airless_solid || magnitude < -10))
            {
                const double flux = global_brightness * pow(magnbase, -magnitude)
                    * fmax(1.0 - eclipse_obscuration(light_source), 1.2e-3);
                if (std::isfinite(flux) && flux > 0)
                {
                    const double flat_sunlight = flux * fmax(0.0, sin(light_source->Decl_as_radians(here)));
                    // The observer flux only includes sources brighter than magnitude -10.
                    observer_sunlight = magnitude < -10 ? std::min(luminous_flux, flat_sunlight) : flat_sunlight;
                    if (magnitude < -10) ambient_flux = fmax(0.0, luminous_flux - flat_sunlight);
                    if (bump_lighting)
                    {
                        direct_flux = flux;
                        solar_sine = std::clamp(light_source->get_equatorial_radius() / light_distance, 0.0, 1.0);
                        terrain_light = rotate3D(to_light * (1 / light_distance), center,
                            cel->location.equatorial_plane.v, cel->location.equatorial_plane.a);
                        terrain_light = rotate3D(terrain_light, center, yaxis, cel->timeofday());
                    }
                }
            }
        }
        const double is_day = airless_solid
            ? adapted_daylight(observer_sunlight, ambient_flux, instellation_scale)
            : adapted_daylight(luminous_flux, 0, instellation_scale);
        const TerrainVector terrain_axes{surface_radius, surface_radius, surface_radius};
        const double normal_lon_step = bump_lighting ? 2 * _pi / std::max(1ul, map->get_width()) : 0;
        const double normal_lat_step = bump_lighting ? _pi / std::max(1ul, map->get_height()) : 0;
        struct TerrainLighting
        {
            Point direction;
            double direct, ambient, solar_radius_sine, daylight, instellation;
            PressureHaze haze;
            std::array<double, 3> tint;
        };
        const TerrainLighting current_lighting{
            terrain_light, direct_flux, ambient_flux, solar_sine, is_day, instellation_scale, haze, terrain_tint};
        const auto terrain_illumination = [&](const TerrainLighting& lighting, double lat, double lon,
            std::optional<double> slope_incidence)
        {
            if (!lighting.direct) return lighting.haze.surface_illumination(lighting.daylight, lighting.tint);
            const auto& direction = lighting.direction;
            const double radial_cosine = cos(lat) * (-sin(lon) * direction.x + cos(lon) * direction.z)
                + sin(lat) * direction.y;
            const double elevation = slope_incidence ? skyline_elevation(lat, lon) : surface.basin_elevation();
            const double exposure = terrain_solar_exposure(radial_cosine, elevation / surface_radius, lighting.solar_radius_sine);
            const double daylight = lighting.direct * fmax(0.0, slope_incidence.value_or(radial_cosine)) * exposure;
            return lighting.haze.surface_illumination(adapted_daylight(daylight, lighting.ambient, lighting.instellation),
                lighting.tint);
        };
        const auto sampled_illumination = [&](const TerrainLighting& lighting, double lat, double lon,
            std::optional<bool> basin = std::nullopt)
        {
            if (!lighting.direct) return lighting.haze.surface_illumination(lighting.daylight, lighting.tint);
            if (basin ? *basin : surface.basin_at(lat, lon)) return terrain_illumination(lighting, lat, lon, std::nullopt);
            const auto normal = terrain_normal(lon, lat, terrain_axes, normal_lon_step, normal_lat_step, skyline_elevation);
            const auto& direction = lighting.direction;
            return terrain_illumination(lighting, lat, lon, normal[0] * direction.x + normal[1] * direction.y
                + normal[2] * direction.z);
        };
        const auto ground_light = sampled_illumination(current_lighting, viewer_lat, viewer_lon);
        const auto surface_color_with_light = [&](const RGB3& sample, const std::array<double, 3>& light)
        {
            return IM_COL32(fmin(255, light[0] * sample.r),
                fmin(255, light[1] * sample.g), fmin(255, light[2] * sample.b), 255);
        };
        const auto lit_surface_color = [&](const RGB3& sample)
        {
            return surface_color_with_light(sample, ground_light);
        };
        const auto water_at = [&](double latitude, double longitude)
        {
            return surface.water_at(latitude, longitude);
        };

        const double surface_eye = fmax(0.01, viewer_eye_height);
        const double surface_lift = p && !gaseous ? p->atmospheric_horizon_lift() : 0.0;
        const auto surface_refraction = SurfaceRefraction::from_lift(surface_radius, surface_eye, surface_lift);
        const double surface_range = surface_refraction.range;
        const double surface_bending = .5 / surface_radius - surface_refraction.curvature;
        const double phase_reach = std::max(surface_range, fmin(fmax(60000.0, surface_range * 8), surface_radius * .15));
        const uint64_t local_phase_revision = map ? map->water_phase_near(viewer_lat, viewer_lon, surface_radius, phase_reach) : 0;
        const unsigned int local_surface_revision = (map ? map->gen : 0u) ^ static_cast<unsigned int>(local_phase_revision * 2654435761u);
        struct HorizonSurfaceContext
        {
            double cos_alt, sin_alt, cos_lat, sin_lat, focal, curvature;
        };
        const bool shared_surface = performance_enabled(30) && !horizon_terrain_cpu_reference;
        const HorizonSurfaceContext surface_context = shared_surface
            ? HorizonSurfaceContext{cos(altitude), sin(altitude), cos(viewer_lat), sin(viewer_lat),
                zoom * dispcx, surface_refraction.curvature}
            : HorizonSurfaceContext{};
        const auto surface_cos_altitude = [&]() { return shared_surface ? surface_context.cos_alt : cos(altitude); };
        const auto surface_sin_altitude = [&]() { return shared_surface ? surface_context.sin_alt : sin(altitude); };
        const auto surface_cos_latitude = [&]() { return shared_surface ? surface_context.cos_lat : cos(viewer_lat); };
        const auto surface_sin_latitude = [&]() { return shared_surface ? surface_context.sin_lat : sin(viewer_lat); };
        const auto surface_focal = [&]() { return shared_surface ? surface_context.focal : zoom * dispcx; };
        const auto surface_curvature = [&]()
        {
            return shared_surface ? surface_context.curvature : surface_refraction.curvature;
        };
        const bool calibrated_skyline = !ocean_world && has_mapped_horizon(cel);
        const double eye_over_basin = calibrated_skyline && surface_water
            ? surface_eye + skyline_elevation(viewer_lat, viewer_lon) - surface.basin_elevation() : surface_eye;
        const DistantSkyline* mapped_skyline = nullptr;
        // A synthetic surface extended to the reference horizon would fill mapped valleys.
        const bool terrain_mesh = show_terrain && surface_biomes
            && !ocean_world && cel->type != lavaworld && !calibrated_skyline;
        struct PrefetchRoute
        {
            CelestialObject* body = nullptr;
            Map* map = nullptr;
            unsigned int generation = 0;
            double latitude = 0, longitude = 0, radius = 0, last_latitude_step = 0, last_longitude_step = 0;
            size_t cursor = 0;
        };
        static PrefetchRoute prefetch_route;
        bool prefetch_walking = false;
        double predicted_latitude = viewer_lat, predicted_longitude = viewer_lon;
        if (performance_enabled(36) && performance_enabled(20) && !horizon_terrain_cpu_reference && terrain_mesh)
        {
            const double dlat = viewer_lat - prefetch_route.latitude;
            const double dlon = std::remainder(viewer_lon - prefetch_route.longitude, 2 * _pi);
            const double distance = surface_radius * hypot(dlat, cos(viewer_lat) * dlon);
            const bool same = prefetch_route.body == cel && prefetch_route.map == map
                && prefetch_route.generation == map->gen && prefetch_route.radius == surface_radius;
            prefetch_walking = same && distance > 1e-6 && distance <= 5 && fabs(dlat) < .01 && fabs(dlon) < .01;
            if (!prefetch_walking || dlat * prefetch_route.last_latitude_step + dlon * prefetch_route.last_longitude_step < 0)
                prefetch_route.cursor = 0;
            if (prefetch_walking)
            {
                predicted_latitude += dlat * 4;
                predicted_longitude += dlon * 4;
                if (predicted_latitude > half_pi)
                {
                    predicted_latitude = _pi - predicted_latitude;
                    predicted_longitude += _pi;
                }
                else if (predicted_latitude < -half_pi)
                {
                    predicted_latitude = -_pi - predicted_latitude;
                    predicted_longitude += _pi;
                }
                predicted_longitude = std::remainder(predicted_longitude, 2 * _pi);
            }
            prefetch_route.body = cel;
            prefetch_route.map = map;
            prefetch_route.generation = map->gen;
            prefetch_route.radius = surface_radius;
            prefetch_route.latitude = viewer_lat;
            prefetch_route.longitude = viewer_lon;
            prefetch_route.last_latitude_step = dlat;
            prefetch_route.last_longitude_step = dlon;
        }
        static HorizonTerrainRaster terrain_raster;
        static bool projected_terrain_valid = false;
        if (!performance_enabled(23)) terrain_raster = HorizonTerrainRaster();
        if (!terrain_mesh || !performance_enabled(23))
        {
            terrain_raster.deactivate();
            projected_terrain_valid = false;
        }
        const auto surface_coord = [&](double distance, double bearing)
        {
            const double arc = distance / surface_radius;
            const double sin_lat = fmax(-1.0, fmin(1.0, surface_sin_latitude() * cos(arc)
                + surface_cos_latitude() * sin(arc) * cos(bearing)));
            const double latitude = asin(sin_lat);
            const double longitude = viewer_lon + atan2(sin(bearing) * sin(arc) * surface_cos_latitude(),
                cos(arc) - surface_sin_latitude() * sin_lat);
            return std::make_pair(latitude, longitude);
        };
        const auto distance_to_level = [&](double slope, double eye)
        {
            const double curvature = surface_curvature();
            const double discriminant = slope * slope - 4.0 * curvature * eye;
            if (discriminant < 0) return double(INFINITY);
            const double denominator = slope + sqrt(discriminant);
            if (eye < 0) return denominator / (2 * curvature);
            return denominator > 0 ? 2.0 * eye / denominator : double(INFINITY);
        };
        struct MappedSurfacePoint
        {
            std::pair<RGB3, SurfaceMaterial> material;
            std::pair<double, double> coordinates;
            std::optional<bool> basin;
        };
        const auto mapped_distance = [&](double bearing, double slope, MappedSurfacePoint* point = nullptr)
        {
            const double distance = mapped_skyline->distance_at_slope(bearing, slope);
            if (!surface_water) return distance;
            auto* material = point ? &point->material : nullptr;
            if (std::isfinite(distance))
            {
                const double arc = distance / surface_radius;
                const double basin_radius = surface_radius + surface.basin_elevation();
                const double half_arc_sine = sin(.5 * arc);
                const double basin_up = -eye_over_basin - 2 * basin_radius * half_arc_sine * half_arc_sine
                    + surface_bending * distance * distance;
                if (fabs(slope * basin_radius * sin(arc) - basin_up) < .01) return distance;
                const auto [lat, lon] = surface_coord(distance, bearing);
                if (!surface.basin_at(lat, lon, material))
                {
                    if (point)
                    {
                        point->coordinates = {lat, lon};
                        point->basin = false;
                    }
                    return distance;
                }
            }

            // The interpolated terrain intersection lies in a basin. Use the
            // level surface only if this ray reaches the basin itself.
            const double level = distance_to_level(-slope, eye_over_basin);
            if (!std::isfinite(level) || level > std::min(2000000.0, surface_radius * .5)) return double(INFINITY);
            const auto [water_lat, water_lon] = surface_coord(level, bearing);
            if (!surface.basin_at(water_lat, water_lon, material)) return double(INFINITY);
            if (point)
            {
                point->coordinates = {water_lat, water_lon};
                point->basin = true;
            }
            return level;
        };
        // The sea stays on the curved base surface; raised terrain has its own depth.
        const auto base_distance = [&](double screen_x, double screen_y)
        {
            const double x = (screen_x - dispcx) / surface_focal();
            const double y = (dispcy - screen_y) / surface_focal();
            const double north = surface_cos_altitude() - y * surface_sin_altitude();
            const double up = y * surface_cos_altitude() + surface_sin_altitude();
            const double slope = up / fmax(1e-12, hypot(x, north));
            if (mapped_skyline) return mapped_distance(azimuth + atan2(x, north), slope);
            const double distance = distance_to_level(-slope, surface_eye);
            return distance <= surface_range ? distance : double(INFINITY);
        };
        // The projected horizon can disappear when every view ray faces the ground.
        bool full_ground_view = !gaseous
            && std::isfinite(base_distance(0, 0))
            && std::isfinite(base_distance(dispcx * 2, 0))
            && std::isfinite(base_distance(0, dispcy * 2))
            && std::isfinite(base_distance(dispcx * 2, dispcy * 2));
        const auto visible_distance = [&](double screen_x, double screen_y)
        {
            return std::min(base_distance(screen_x, screen_y), terrain_raster.distance_at(screen_x, screen_y));
        };
        const auto ground_coord_at_depth = [&](double screen_x, double screen_y, double depth)
        {
            const double x = (screen_x - dispcx) / surface_focal();
            const double y = (dispcy - screen_y) / surface_focal();
            const double north = surface_cos_altitude() - y * surface_sin_altitude();
            const double distance = std::isfinite(depth) ? depth : surface_range;
            return surface_coord(distance, azimuth + atan2(x, north));
        };
        const auto ground_coord = [&](double screen_x, double screen_y)
        {
            return ground_coord_at_depth(screen_x, screen_y, visible_distance(screen_x, screen_y));
        };

        if (performance_enabled(37) && !horizon_terrain_cpu_reference && surface.has_biomes() && map && map->is_complete())
        {
            const double hint_distance = base_distance(dispcx, dispcy * 1.9);
            if (std::isfinite(hint_distance))
            {
                const auto hint = surface_coord(hint_distance, azimuth);
                const double maximum_error = .25 * surface_eye / std::max(1.0, zoom * dispcx);
                if (local_surface_tile.configure(static_cast<uint32_t>(whereami), map, map->gen, surface_radius,
                    hint.first, hint.second, shore_displacement, maximum_error))
                {
                    surface.use_local_tile(local_surface_tile);
                    local_surface_tile_active = true;
                }
            }
        }

        rgb.r = fmin(255, ground_light[0]*rgb.r);
        rgb.g = fmin(255, ground_light[1]*rgb.g);
        rgb.b = fmin(255, ground_light[2]*rgb.b);

        if (p && p->type == lavaworld && p->night_map)
        {
            RGB3 nrgb = p->night_map->color_at(viewer_lat, viewer_lon);
            double xlavabrt = 3.0 * pow(magnbase,  sky_mag_shift);
            rgb.r = std::fmin(255, (double)rgb.r + xlavabrt * nrgb.r);
            rgb.g = std::fmin(255, (double)rgb.g + xlavabrt * nrgb.g);
            rgb.b = std::fmin(255, (double)rgb.b + xlavabrt * nrgb.b);
        }

        double hzheight[hznodes], calibrated_horizon_x[hznodes];
        const double* terrain_horizon_x = calibrated_skyline ? calibrated_horizon_x : hz_dx;
        if (show_terrain && !gaseous && !ocean_world && !terrain_mesh && !calibrated_skyline)
        {
            // The raw noise shape and distant bump relief depend only on where the viewer is standing,
            // so they are cached and regenerated when viewer_lat/viewer_lon/whereami/eye_height changes.
            static double cached_raw_noise[hznodes];
            static double cached_bump_relief[hznodes];
            static double cached_raw_min = 0;
            static double cached_lat = 1e293, cached_lon = 1e293;
            static int cached_whereami = -2;
            static double cached_eye_height = -1.0;
            static double cached_surface_lift = NAN;
            static PerlinNoise skyline_noise;
            static SurfaceFieldCache skyline_field;
            static std::array<SurfaceFieldCache::Patch, hznodes> skyline_patches;
            static const auto skyline_directions = []()
            {
                std::array<std::array<double, 2>, hznodes> result;
                for (int index = 0; index < hznodes; ++index)
                {
                    const double angle = _pi * 2 * index / hznodes;
                    result[index] = {sin(angle), cos(angle)};
                }
                return result;
            }();
            static Map *cached_bump_map = nullptr;
            static unsigned int cached_bump_generation = 0;
            static double cached_radius = 0;
            static bool cached_cpu_reference = false;
            static auto cached_material_key = material_key;

            if (cached_whereami != whereami || cached_lat != viewer_lat || cached_lon != viewer_lon
                || cached_eye_height != viewer_eye_height || cached_surface_lift != surface_lift || cached_bump_map != cel->surf_map
                || cached_bump_generation != local_surface_revision || cached_radius != surface_radius
                || cached_material_key != material_key
                || cached_cpu_reference != (horizon_terrain_cpu_reference || !performance_enabled(21)))
            {
                if (cached_whereami != whereami)
                {
                    skyline_noise.reseed(static_cast<uint32_t>(whereami) * 2654435761u + 0xb0ad1ceau);
                }
                double R_planet = shared_surface ? surface_radius : cel->get_equatorial_radius();
                if (R_planet <= 0)
                {
                    R_planet = cel->volumetric_mean_radius;
                }
                if (R_planet <= 0)
                {
                    R_planet = earth_radius;
                }
                // A continuous field around a distant ring on the planet. The
                // same location gives the same skyline, independent of travel history.
                const double spatial_scale = 50000.0;
                skyline_field.configure(static_cast<std::uint64_t>(whereami), R_planet, 8.0);
                const auto sample_skyline = [&](double x, double y, double z)
                {
                    const double scale = R_planet / spatial_scale;
                    return horizon_noise_value(skyline_noise, x * scale, y * scale, z * scale, 29);
                };
                const double ring_angle = std::min(0.19, 9500.0 / R_planet);
                const double sin_lat = surface_sin_latitude(), cos_lat = surface_cos_latitude();
                const double sin_lon = sin(viewer_lon), cos_lon = cos(viewer_lon);
                const double radial = R_planet * cos(ring_angle) / spatial_scale;
                const double ring_distance = R_planet * sin(ring_angle);
                cached_raw_min = 9999;
                for (j = 0; j < hznodes; j++)
                {
                    const double north = ring_distance * skyline_directions[j][1] / spatial_scale;
                    const double east = ring_distance * skyline_directions[j][0] / spatial_scale;
                    const double equatorial = radial * cos_lat - north * sin_lat;
                    const double nx = equatorial * cos_lon - east * sin_lon;
                    const double ny = equatorial * sin_lon + east * cos_lon;
                    const double nz = radial * sin_lat + north * cos_lat;
                    cached_raw_noise[j] = .5 + .5 * skyline_field.value(nx, ny, nz, sample_skyline,
                        horizon_terrain_cpu_reference || !performance_enabled(21) ? nullptr : &skyline_patches[j]);
                    if (cached_raw_noise[j] < cached_raw_min)
                    {
                        cached_raw_min = cached_raw_noise[j];
                    }
                }

                bool has_bump = (cel->surf_map && cel->surf_map->has_bump_data());
                double h_eye = shared_surface ? surface_eye : fmax(0.01, viewer_eye_height);
                double geom_dist = surface_range;
                double E0 = has_bump ? skyline_elevation(viewer_lat, viewer_lon) : 0.0;
                double hz_dip = surface_refraction.dip;

                std::array<std::array<double, 3>, 8> bump_steps;
                const double max_dist = fmin(250000.0, R_planet * 0.1);
                for (int step = 0; step < 8; ++step)
                {
                    const double fraction = (step + 1.0) / 8.0;
                    const double distance = geom_dist + (max_dist - geom_dist) * (fraction * fraction);
                    bump_steps[step] = {distance, sin(distance / R_planet), cos(distance / R_planet)};
                }
                for (j = 0; j < hznodes; j++)
                {
                    cached_bump_relief[j] = 0.0;
                    if (has_bump)
                    {
                        double max_alpha = -hz_dip;
                        for (int s_step = 1; s_step <= 8; s_step++)
                        {
                            const double s = bump_steps[s_step - 1][0];
                            const double sine = bump_steps[s_step - 1][1], cosine = bump_steps[s_step - 1][2];
                            double sin_phi = sin_lat * cosine + cos_lat * sine * skyline_directions[j][1];
                            sin_phi = fmax(-1.0, fmin(1.0, sin_phi));
                            double phi = asin(sin_phi);
                            double d_lon = atan2(skyline_directions[j][0] * sine * cos_lat, cosine - sin_lat * sin_phi);
                            double lam = viewer_lon + d_lon;
                            double Es = skyline_elevation(phi, lam);
                            double h_apparent = (Es - E0) - surface_refraction.curvature * s * s;
                            double alpha = (h_apparent - h_eye) / s;
                            if (alpha > max_alpha)
                            {
                                max_alpha = alpha;
                            }
                        }
                        if (max_alpha > -hz_dip)
                        {
                            cached_bump_relief[j] = (max_alpha + hz_dip);
                        }
                    }
                }

                cached_lat = viewer_lat;
                cached_lon = viewer_lon;
                cached_whereami = whereami;
                cached_eye_height = viewer_eye_height;
                cached_surface_lift = surface_lift;
                cached_bump_map = cel->surf_map;
                cached_bump_generation = local_surface_revision;
                cached_material_key = material_key;
                cached_radius = surface_radius;
                cached_cpu_reference = horizon_terrain_cpu_reference || !performance_enabled(21);
            }

            double terrain_height = dispcx * 0.08 * zoom;
            static FrameScratch<double> coastal_relief_scratch;
            static FrameScratch<bool> coastal_water_scratch;
            std::vector<double> local_coastal_relief;
            std::vector<bool> local_coastal_water;
            auto& coastal_relief = frame_scratch_enabled()
                ? coastal_relief_scratch.acquire(whereami, dispcx * 2, dispcy * 2) : local_coastal_relief;
            auto& coastal_water = frame_scratch_enabled()
                ? coastal_water_scratch.acquire(whereami, dispcx * 2, dispcy * 2) : local_coastal_water;
            coastal_relief.resize(hznodes);
            coastal_water.assign(hznodes, false);
            for (j = 0; j < hznodes; j++)
            {
                double bump_px = (horizon_distant_terrain && horizon_distant_terrain_lighting)
                    ? 0.0 : cached_bump_relief[j] * dispcx * zoom;
                double proc_px = terrain_height * (cached_raw_noise[j] - cached_raw_min) * 2.5;
                hzheight[j] = hz_dy[j] - (bump_px + proc_px);
                coastal_relief[j] = (bump_px + proc_px) * surface_range / (dispcx * zoom);
                if (surface_water)
                {
                    const auto coord = surface_coord(surface_range, 2.0 * _pi * j / hznodes);
                    coastal_water[j] = water_at(coord.first, coord.second);
                }
            }
            if (surface_water)
            {
                const double ring_spacing = surface_radius * sin(surface_range / surface_radius) * 2.0 * _pi / hznodes;
                taper_coastal_relief(coastal_relief, coastal_water, ring_spacing, 4.0 * fiftyseventh);
                for (j = 0; j < hznodes; ++j)
                {
                    hzheight[j] = hz_dy[j] - coastal_relief[j] * dispcx * zoom / surface_range;
                }
            }
        }
        else
        {
            for (j = 0; j < hznodes; j++)
            {
                hzheight[j] = hz_dy[j];
            }
        }

        const DistantSkyline* lit_distant_skyline = nullptr;
        #if horizon_distant_terrain
        if (show_terrain && !gaseous && !ocean_world && cel->surf_map
            && cel->surf_map->is_complete() && cel->surf_map->has_bump_data())
        {
            static DistantSkyline distant_skyline;
            static auto skyline_material_key = material_key;
            if (skyline_material_key != material_key)
            {
                distant_skyline = DistantSkyline{};
                skyline_material_key = material_key;
            }
            distant_skyline.update(cel->surf_map, local_surface_revision, whereami,
                viewer_lat, viewer_lon, surface_radius, surface_eye, surface_refraction.curvature,
                skyline_elevation, horizon_distant_terrain_lighting && !calibrated_skyline, calibrated_skyline);
            if (horizon_distant_terrain_lighting && !calibrated_skyline) lit_distant_skyline = &distant_skyline;
            if (calibrated_skyline)
            {
                mapped_skyline = &distant_skyline;
                const auto below_skyline = [&](double screen_x, double screen_y)
                {
                    const double x = (screen_x - dispcx) / surface_focal();
                    const double y = (dispcy - screen_y) / surface_focal();
                    const double north = surface_cos_altitude() - y * surface_sin_altitude();
                    const double up = y * surface_cos_altitude() + surface_sin_altitude();
                    return atan2(up, hypot(x, north)) <= distant_skyline.angle(azimuth + atan2(x, north));
                };
                full_ground_view = below_skyline(0, 0) && below_skyline(dispcx * 2, 0)
                    && below_skyline(0, dispcy * 2) && below_skyline(dispcx * 2, dispcy * 2);
            }
            for (int node = 0; node < hznodes; ++node)
            {
                const double bearing = 2 * _pi * node / hznodes;
                const double elevation = distant_skyline.angle(bearing);
                const Point direction(sin(bearing) * cos(elevation), sin(elevation), cos(bearing) * cos(elevation));
                const Cartesian2D projected(direction, azimuth, altitude, zoom);
                if (calibrated_skyline)
                {
                    calibrated_horizon_x[node] = projected.x > -1e20 && std::isfinite(projected.x)
                        ? projected.x * dispcx + dispcx : -1e9;
                    hzheight[node] = std::isfinite(projected.y) ? projected.y * dispcx + dispcy : -1e9;
                }
                else if (projected.x > -1e20 && std::isfinite(projected.y))
                {
                    hzheight[node] = fmin(hzheight[node], projected.y * dispcx + dispcy);
                }
            }
        }
        #endif

        #if lavaworld_heat_shimmer
        if (show_terrain)
        {
            if (p && p->type == lavaworld)
            {
                double t_shimmer = ImGui::GetTime();
                double amp_px = dispcx * 0.0016 * zoom;
                for (j = 0; j < hznodes; j++)
                {
                    double shim = sin(j * 0.63 + 0.4) * sin(t_shimmer * 16.2) * 0.45
                                + sin(j * 1.47 + 1.9) * cos(t_shimmer * 23.7) * 0.35
                                + cos(j * 2.89 + 0.8) * sin(t_shimmer * 37.4) * 0.20;
                    hzheight[j] += shim * amp_px;
                }
            }
        }
        #endif

        double hz_fx = -1e9, hz_y = 1e9, hz_y1 = 1e9, hz_fy = 1e9;
        ImVec2 points[4];
        bool faded = !dragging && gaseous;
        ImU32 terraincol = IM_COL32(rgb.r, rgb.g, rgb.b, 255);
        #if lavaworld_crust_fissures
        if (show_terrain)
        {
            if (p && p->type == lavaworld)
            {
                int crust_r = (int)fmin(55.0, fmax(18.0, rgb.r * 0.22));
                int crust_g = (int)fmin(42.0, fmax(14.0, rgb.g * 0.18));
                int crust_b = (int)fmin(42.0, fmax(14.0, rgb.b * 0.18));
                terraincol = IM_COL32(crust_r, crust_g, crust_b, 255);
            }
        }
        #endif

        const ImU32 unveiled_terraincol = terraincol;
        terraincol = pressure_haze_color(haze, terraincol, surface_range);
        if (faded)
        {
            const double bluing = 0.9;
            const int fadelength = 250 * zoom, fader = (1.0 - bluing)*rgb.r, fadeg = (1.0 - 0.5*bluing)*rgb.g;
            const double fademult = 255.0 / fadelength,
                fademr = (double)(rgb.r - fader) / fadelength, fademg = (double)(rgb.g - fadeg) / fadelength;

            // The gaseous boundary is a smooth horizontal ring. Project its forward
            // point directly; the first ring sample can lie near the camera plane
            // and jump across the screen when the heading crosses west.
            const double dip = acos(surface_radius / (surface_radius + surface_eye));
            const double relative_elevation = -dip - altitude;
            if (relative_elevation <= -half_pi)
            {
                hz_y = dispcy * 2;
            }
            else if (relative_elevation >= half_pi)
            {
                hz_y = -fadelength;
            }
            else
            {
                // Once the fade ends above the viewport, paint the whole view.
                hz_y = fmax(-fadelength, dispcy - tan(relative_elevation) * dispcx * zoom);
            }
            hz_y1 = hz_y;
            if (hz_y < dispcy*2)
            {
                for (l=0; l<=fadelength; l++)
                {
                    ImU32 fadecol = IM_COL32(fader + fademr*l, fadeg + fademg*l, rgb.b, fademult*l);
                    points[0] = ImVec2(dispcx*2, hz_y1);
                    points[1] = ImVec2(0, hz_y);
                    points[2] = ImVec2(0, hz_y+2);
                    points[3] = ImVec2(dispcx*2, hz_y1+2);

                    ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points, 4, fadecol);

                    hz_y += 1;
                    hz_y1 += 1;
                }

                points[0] = ImVec2(dispcx*2, hz_y1);
                points[1] = ImVec2(0, hz_y);
                points[2] = ImVec2(0, dispcy*2);
                points[3] = ImVec2(dispcx*2, dispcy*2);

                ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points, 4, terraincol);
            }

            hz_fy = hz_y;
        }
        else if (full_ground_view && !mapped_skyline)
        {
            if (!veiled_uniform_ground)
            {
                ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2(dispcx * 2, dispcy * 2), terraincol);
            }
        }
        else if (!veiled_uniform_ground && !mapped_skyline)
        {
            const double* background_x = surface_water ? hz_dx : terrain_horizon_x;
            const double* background_y = surface_water ? hz_dy : hzheight;
            int prior_horizon = -1;
            for (j = 0; j <= hznodes; j++)
            {
                if (performance_enabled(26) && !horizon_terrain_cpu_reference && prior_horizon >= 0
                    && altitude <= fiftyseventh * 40)
                {
                    for (int end = std::min(j + 7, hznodes); end > j; --end)
                    {
                        const double first_x = background_x[prior_horizon % hznodes], last_x = background_x[end % hznodes];
                        const bool offscreen = fmax(first_x, last_x) < -3 || fmin(first_x, last_x) > dispcx * 2 + 3;
                        const double error = horizon_quality.silhouette_error();
                        if ((offscreen || error > .025)
                            && horizon_segment_within(background_x, background_y, hznodes, prior_horizon, end, error))
                        {
                            terrain_lod_stats.horizon_segments_removed += end - j;
                            j = end;
                            break;
                        }
                    }
                }
                if (background_x[j%hznodes] > -1e5 && background_y[j%hznodes] > -1e5)
                {
                    j1 = j%hznodes;
                    if (hz_fx > -1e8 && hz_fy < 1e8 && hz_fy > -1e4 && background_y[j1] > -1e4 && fabs(hz_fx-background_x[j1]) < dispcx * zoom)
                    {
                        if (altitude > (fiftyseventh * 40) && (background_y[j1] <= 0 || hz_fy <= 0))
                        {
                            goto _skip_hz_element;
                        }
                        hz_y = background_y[j1];
                        hz_y1 = hz_fy;

                        points[0] = ImVec2(hz_fx, hz_y1);
                        points[1] = ImVec2(background_x[j1]+1, hz_y);
                        points[2] = ImVec2(background_x[j1]+1, dispcy*2);
                        points[3] = ImVec2(hz_fx, dispcy*2);

                        ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(points, 4, terraincol);
                    }

                    _skip_hz_element:
                    hz_fx = background_x[j1];
                    hz_fy = background_y[j1];
                    prior_horizon = j;
                }
            }
        }

        // Measure visible horizon line screen bounds and per-column horizon heights
        double min_hz_y = full_ground_view ? 0 : 1e9;
        int screen_w = (int)(dispcx * 2.0);
        struct GroundPixel
        {
            double depth = 0;
            uint32_t generation = 0;
            RGB3 color;
            bool water = false;
            bool ice = false;
        };
        static std::vector<GroundPixel> ground_pixels;
        static uint32_t ground_pixel_generation = 1;
        bool use_ground_pixels = false;
        const auto ground_pixel_is_water = [&](int x, int y)
        {
            const size_t index = static_cast<size_t>(y) * screen_w + x;
            if (use_ground_pixels && index < ground_pixels.size())
            {
                const auto& pixel = ground_pixels[index];
                if (pixel.generation == ground_pixel_generation
                    && (std::isfinite(pixel.depth) || (!terrain_mesh && !std::isnan(pixel.depth))))
                    return pixel.water;
            }
            const auto coord = ground_coord(x + 0.5, y + 0.5);
            return surface.water_at(coord.first, coord.second);
        };

        static std::vector<double> retained_horizon_columns;
        std::vector<double> temporary_horizon_columns;
        static FrameScratch<double> horizon_columns_scratch;
        auto& min_hz_y_at_x = frame_scratch_enabled()
            ? horizon_columns_scratch.acquire(whereami, screen_w, dispcy * 2)
            : ((performance_enabled(25) && !horizon_terrain_cpu_reference) ? retained_horizon_columns : temporary_horizon_columns);
        min_hz_y_at_x.assign(screen_w > 0 ? screen_w : 1, min_hz_y);

        for (j = 0; j < hznodes; j++)
        {
            const bool on_screen = calibrated_skyline
                ? terrain_horizon_x[j] >= 0 && terrain_horizon_x[j] < screen_w : draw_marker[j];
            if (on_screen && hzheight[j] > -1e4 && hzheight[j] < 1e5)
            {
                if (hzheight[j] < min_hz_y)
                {
                    min_hz_y = hzheight[j];
                }
            }
        }
        if (min_hz_y > dispcy * 2)
        {
            min_hz_y = dispcy;
        }

        for (j = 0; j <= hznodes; j++)
        {
            int j0 = (j + hznodes - 1) % hznodes;
            int j1_idx = j % hznodes;
            if (terrain_horizon_x[j0] > -1e5 && terrain_horizon_x[j1_idx] > -1e5 && hzheight[j0] > -1e4 && hzheight[j1_idx] > -1e4)
            {
                double x_left = terrain_horizon_x[j0];
                double x_right = terrain_horizon_x[j1_idx];
                double y_left = hzheight[j0];
                double y_right = hzheight[j1_idx];
                if (fabs(x_left - x_right) < dispcx * zoom)
                {
                    if (x_left > x_right)
                    {
                        std::swap(x_left, x_right);
                        std::swap(y_left, y_right);
                    }
                    int ix_start = fmax(0, (int)floor(x_left));
                    int ix_end = fmin(screen_w - 1, (int)ceil(x_right));
                    double span_x = x_right - x_left;
                    for (int ix = ix_start; ix <= ix_end; ix++)
                    {
                        double t_seg = (span_x > 0.001) ? (ix - x_left) / span_x : 0.0;
                        t_seg = fmax(0.0, fmin(1.0, t_seg));
                        double y_val = y_left + (y_right - y_left) * t_seg;
                        if (y_val < min_hz_y_at_x[ix])
                        {
                            min_hz_y_at_x[ix] = y_val;
                        }
                    }
                }
            }
        }

        #if distant_biome_pixel_sampling
        static std::vector<double> retained_base_columns;
        std::vector<double> temporary_base_columns;
        static FrameScratch<double> base_columns_scratch;
        auto& base_horizon_y_at_x = frame_scratch_enabled()
            ? base_columns_scratch.acquire(whereami, screen_w, dispcy * 2)
            : ((performance_enabled(25) && !horizon_terrain_cpu_reference) ? retained_base_columns : temporary_base_columns);
        base_horizon_y_at_x = min_hz_y_at_x;
        #endif
        const double relief_start = fmin(fmax(150.0, surface_range * 0.15), surface_radius * 0.01);
        if (terrain_mesh)
        {
            constexpr int terrain_columns = 512;
            constexpr int terrain_rows = 40;
            static std::vector<HorizonTerrainVertex> mesh;
            static std::vector<double> terrain_up;
            static std::uint64_t mesh_epoch = 0;
            struct AdaptiveTerrainPatch
            {
                int row, column;
                bool uniform = false;
                TerrainLodError error;
            };
            static std::vector<AdaptiveTerrainPatch> adaptive_patches;
            bool gpu_mesh_noise = false;
            #if horizon_gpu_mesh_generation
            gpu_mesh_noise = !horizon_mesh_gpu_reference && map->is_complete();
            #endif
            // Keep world sampling patches independent of the observer-relative mesh geometry.
            auto mesh_key = std::make_tuple(whereami, map, surface_radius,
                map->gen, p ? p->has_water : 0.0f, water_favorable,
                p ? p->vegetation_r : 0, p ? p->vegetation_g : 0, p ? p->vegetation_b : 0, shore_displacement,
                gpu_mesh_noise, horizon_terrain_cpu_reference, performance_enabled(20), (performance_enabled(25) && !horizon_terrain_cpu_reference),
                performance_enabled(26) && !horizon_terrain_cpu_reference);
            static decltype(mesh_key) saved_mesh_key;
            auto mesh_view = std::make_tuple(viewer_lat, viewer_lon, surface_eye, surface_lift);
            static decltype(mesh_view) saved_mesh_view;
            static bool mesh_valid = false;
            static double mesh_build_ms = 0;
            const double walk_north = surface_radius * (viewer_lat - std::get<0>(saved_mesh_view));
            const double walk_east = surface_radius * cos(viewer_lat)
                * std::remainder(viewer_lon - std::get<1>(saved_mesh_view), 2 * _pi);
            // Retain the sampled mesh within a short walk and translate its projection.
            // Its first ring is already well outside this small observer displacement.
            const bool walking_mesh = walking_input && std::isfinite(horizon_ground_motion_budget_ms);
            const bool translate_mesh = horizon_motion_ground_sampling && !horizon_terrain_cpu_reference
                && (walking_mesh || mesh_build_ms > std::max(35.0, horizon_ground_motion_budget_ms))
                && std::get<2>(mesh_view) == std::get<2>(saved_mesh_view)
                && std::get<3>(mesh_view) == std::get<3>(saved_mesh_view)
                && fabs(viewer_lat) < half_pi - .001
                && hypot(walk_north, walk_east) < std::min(12.0, relief_start * .02);
            if (!mesh_valid || saved_mesh_key != mesh_key || (saved_mesh_view != mesh_view && !translate_mesh))
            {
                const auto mesh_started = std::chrono::steady_clock::now();
                static PerlinNoise relief_noise;
                static int relief_world = -2;
                if (relief_world != whereami)
                {
                    relief_noise.reseed(static_cast<uint32_t>(whereami) * 2654435761u + 0xb0ad1ceau);
                    relief_world = whereami;
                }
                static SurfaceFieldCache relief_field;
                static std::vector<SurfaceFieldCache::Patch> relief_patches;
                relief_patches.resize(terrain_rows * terrain_columns);
                static std::vector<SurfaceSampler::WaterPatch> water_patches;
                water_patches.resize(terrain_rows * terrain_columns);
                relief_field.configure(static_cast<std::uint64_t>(whereami), surface_radius, 128.0);
                const auto sample_relief = [&](double x, double y, double z)
                {
                    const double scale = surface_radius / 50000.0;
                    return horizon_noise_value(relief_noise, x * scale, y * scale, z * scale, 12);
                };
                const double far_range = fmin(fmax(60000.0, surface_range * 8.0), surface_radius * 0.15);
                const double base_elevation = map->has_bump_data()
                    ? skyline_elevation(viewer_lat, viewer_lon) : 0.0;
                static const auto directions = []()
                {
                    std::array<std::array<double, 3>, terrain_columns> result;
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        const double angle = 2.0 * _pi * column / terrain_columns;
                        result[column] = {angle, sin(angle), cos(angle)};
                    }
                    return result;
                }();
                std::array<double, terrain_rows> row_distances, row_sines, row_cosines;
                for (int row = 0; row < terrain_rows; ++row)
                {
                    row_distances[row] = relief_start * pow(far_range / relief_start,
                        static_cast<double>(row) / (terrain_rows - 1));
                    row_sines[row] = sin(row_distances[row] / surface_radius);
                    row_cosines[row] = cos(row_distances[row] / surface_radius);
                }
                const double latitude_sine = surface_sin_latitude(), latitude_cosine = surface_cos_latitude();
                const auto ring_coordinate = [&](int row, int column)
                {
                    const double sin_lat = fmax(-1.0, fmin(1.0, latitude_sine * row_cosines[row]
                        + latitude_cosine * row_sines[row] * directions[column][2]));
                    return std::make_pair(asin(sin_lat), viewer_lon + atan2(directions[column][1]
                        * row_sines[row] * latitude_cosine, row_cosines[row] - latitude_sine * sin_lat));
                };
                mesh.resize(terrain_rows * terrain_columns);
                std::vector<std::pair<double, double>> mesh_coordinates;
                std::vector<double> gpu_totals;
                double gpu_weight = 0;
                bool gpu_generated = false;
                if (gpu_mesh_noise)
                {
                    std::vector<std::array<double, 3>> positions;
                    positions.reserve(mesh.size());
                    mesh_coordinates.reserve(mesh.size());
                    for (int row = 0; row < terrain_rows; ++row)
                    {
                        const double distance = row_distances[row];
                        for (int column = 0; column < terrain_columns; ++column)
                        {
                            const double bearing = directions[column][0];
                            const auto coord = (horizon_terrain_cpu_reference || !performance_enabled(20)) ? surface_coord(distance, bearing) : ring_coordinate(row, column);
                            mesh_coordinates.push_back(coord);
                            positions.push_back({surface_radius * cos(coord.first) * cos(coord.second) / 50000.0,
                                surface_radius * cos(coord.first) * sin(coord.second) / 50000.0,
                                surface_radius * sin(coord.first) / 50000.0});
                        }
                    }
                    double amplitude = 1;
                    for (int octave = 0; octave < 12; ++octave)
                    {
                        gpu_weight += amplitude;
                        amplitude *= 0.8559;
                    }
                    gpu_generated = generate_horizon_mesh_gpu(positions, relief_noise, gpu_totals);
                }
                static FrameScratch<double> row_relief_scratch;
                static FrameScratch<bool> row_water_scratch;
                std::vector<double> local_row_relief;
                std::vector<bool> local_row_water;
                auto& row_relief = frame_scratch_enabled()
                    ? row_relief_scratch.acquire(whereami, dispcx * 2, dispcy * 2) : local_row_relief;
                auto& row_water = frame_scratch_enabled()
                    ? row_water_scratch.acquire(whereami, dispcx * 2, dispcy * 2) : local_row_water;
                row_relief.resize(terrain_columns);
                row_water.resize(terrain_columns);
                for (int row = 0; row < terrain_rows; ++row)
                {
                    const double distance = row_distances[row];
                    const double rise = std::clamp((distance - relief_start) / (1.5 * surface_range), 0.0, 1.0);
                    const double ramp = rise * rise * (3.0 - 2.0 * rise);
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        const double bearing = directions[column][0];
                        const size_t sample = row * terrain_columns + column;
                        const auto coord = mesh_coordinates.empty()
                            ? ((horizon_terrain_cpu_reference || !performance_enabled(20)) ? surface_coord(distance, bearing) : ring_coordinate(row, column))
                            : mesh_coordinates[sample];
                        double total = 0, weight = 0;
                        if (gpu_generated)
                        {
                            total = gpu_totals[sample];
                            weight = gpu_weight;
                        }
                        else
                        {
                            total = relief_field.value(cos(coord.first) * cos(coord.second),
                                cos(coord.first) * sin(coord.second), sin(coord.first), sample_relief,
                                horizon_terrain_cpu_reference || !performance_enabled(20) ? nullptr : &relief_patches[sample]);
                            weight = 1;
                        }
                        const double procedural = surface_range * 0.2 * fmax(0.0, 0.15 + 0.5 * total / weight);
                        const double bump = map->has_bump_data()
                            ? fmax(0.0, map->elevation_at_bilinear(coord.first, coord.second) - base_elevation) : 0.0;
                        row_relief[column] = (procedural + bump) * ramp;
                        row_water[column] = (horizon_terrain_cpu_reference || !performance_enabled(20)) ? surface.basin_at(coord.first, coord.second)
                            : surface.water_at(coord.first, coord.second, water_patches[sample], true);
                        HorizonTerrainVertex &vertex = mesh[row * terrain_columns + column];
                        vertex.distance = distance;
                        vertex.bearing = bearing;
                    }
                    if (surface_water)
                    {
                        const double spacing = surface_radius * sin(distance / surface_radius) * 2.0 * _pi / terrain_columns;
                        taper_coastal_relief(row_relief, row_water, spacing, 4.0 * fiftyseventh);
                    }
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        mesh[row * terrain_columns + column].elevation = row_relief[column];
                    }
                }
                // Bound radial slopes as well as slopes around each coastal ring.
                const double coastal_slope = tan(4.0 * fiftyseventh);
                for (int row = 1; row < terrain_rows; ++row)
                {
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        HorizonTerrainVertex &vertex = mesh[row * terrain_columns + column];
                        const HorizonTerrainVertex &prior = mesh[(row - 1) * terrain_columns + column];
                        vertex.elevation = fmin(vertex.elevation, prior.elevation
                            + (vertex.distance - prior.distance) * coastal_slope);
                    }
                }
                for (int row = terrain_rows - 2; row >= 0; --row)
                {
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        HorizonTerrainVertex &vertex = mesh[row * terrain_columns + column];
                        const HorizonTerrainVertex &next = mesh[(row + 1) * terrain_columns + column];
                        vertex.elevation = fmin(vertex.elevation, next.elevation
                            + (next.distance - vertex.distance) * coastal_slope);
                    }
                }
                if ((performance_enabled(25) && !horizon_terrain_cpu_reference))
                {
                    terrain_up.resize(mesh.size());
                    for (size_t vertex = 0; vertex < mesh.size(); ++vertex)
                    {
                        const auto& source = mesh[vertex];
                        const double refraction = surface_bending * source.distance * source.distance;
                        terrain_up[vertex] = source.elevation - surface_eye
                            - source.distance * source.distance / (2.0 * surface_radius) + refraction;
                    }
                }
                adaptive_patches.clear();
                if (performance_enabled(26) && !horizon_terrain_cpu_reference)
                {
                    for (int row = 0; row + 4 < terrain_rows; row += 4)
                    {
                        for (int column = 0; column < terrain_columns; column += 2)
                        {
                            AdaptiveTerrainPatch patch{row, column, false, {}};
                            const double middle_distance = row_distances[row + 2];
                            const double middle_bearing = directions[(column + 1) % terrain_columns][0];
                            const auto coordinate = surface_coord(middle_distance, middle_bearing);
                            const double radial_bound = fmax(middle_distance - row_distances[row],
                                row_distances[row + 4] - middle_distance);
                            const double angle_bound = (radial_bound + row_distances[row + 4] * 2 * _pi / terrain_columns)
                                / surface_radius;
                            SurfaceSampler::Sample material;
                            patch.uniform = surface.uniform_sample(coordinate.first, coordinate.second, angle_bound, material)
                                && !material.water;
                            if (patch.uniform)
                            {
                                std::array<std::array<double, 4>, 15> points;
                                for (int dr = 0; dr <= 4; ++dr)
                                {
                                    for (int dc = 0; dc <= 2; ++dc)
                                    {
                                        const int sector = (column + dc) % terrain_columns;
                                        const auto& source = mesh[(row + dr) * terrain_columns + sector];
                                        const double refraction = surface_bending * source.distance * source.distance;
                                        const double up = source.elevation - surface_eye
                                            - source.distance * source.distance / (2.0 * surface_radius) + refraction;
                                        points[dr * 3 + dc] = {source.distance * directions[sector][1],
                                            source.distance * directions[sector][2], up, source.distance};
                                    }
                                }
                                patch.error.prepare(points);
                            }
                            adaptive_patches.push_back(patch);
                        }
                    }
                }
                if (performance_enabled(36) && prefetch_walking)
                {
                    const int slot = whereami;
                    CelestialObject* const body = cel;
                    Map* const source_map = map;
                    const unsigned int generation = map->gen;
                    const double origin_latitude = viewer_lat, origin_longitude = viewer_lon;
                    const double origin_azimuth = azimuth, original_eye = viewer_eye_height;
                    const auto original_type = cel->type;
                    const double original_radius = cel->volumetric_mean_radius, original_oblateness = cel->oblateness;
                    const double radius = surface_radius;
                    const int facing = (static_cast<int>(std::llround(azimuth * terrain_columns / (2 * _pi)))
                        % terrain_columns + terrain_columns) % terrain_columns;
                    auto* field = &relief_field;
                    auto* noise = &relief_noise;
                    surface_prefetch.schedule([=]()
                    {
                        return view_mode == vm_horizon && cels && whereami == slot && slot >= 0 && slot < ncelobjs && cels[slot] == body
                            && !body->deleted && body->surf_map == source_map && source_map && source_map->gen == generation
                            && viewer_lat == origin_latitude && viewer_lon == origin_longitude
                            && azimuth == origin_azimuth && viewer_eye_height == original_eye && body->type == original_type
                            && body->volumetric_mean_radius == original_radius && body->oblateness == original_oblateness;
                    }, [=]() mutable
                    {
                        const size_t cursor = prefetch_route.cursor;
                        prefetch_route.cursor = (cursor + 1) % (terrain_rows * terrain_columns);
                        const int row = cursor / terrain_columns, offset = cursor % terrain_columns;
                        const int delta = offset & 1 ? -(offset + 1) / 2 : offset / 2;
                        const int column = (facing + delta + terrain_columns) % terrain_columns;
                        const double bearing = 2 * _pi * column / terrain_columns;
                        const double arc = row_distances[row] / radius;
                        const double sine = std::clamp(sin(predicted_latitude) * cos(arc)
                            + cos(predicted_latitude) * sin(arc) * cos(bearing), -1.0, 1.0);
                        const double latitude = asin(sine);
                        const double longitude = predicted_longitude + atan2(sin(bearing) * sin(arc) * cos(predicted_latitude),
                            cos(arc) - sin(predicted_latitude) * sine);
                        const auto sample = [=](double x, double y, double z)
                        {
                            const double scale = radius / 50000.0;
                            return horizon_noise_value(*noise, x * scale, y * scale, z * scale, 12);
                        };
                        field->value(cos(latitude) * cos(longitude), cos(latitude) * sin(longitude), sin(latitude), sample);
                        return true;
                    });
                }
                saved_mesh_key = mesh_key;
                saved_mesh_view = mesh_view;
                mesh_valid = true;
                mesh_build_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - mesh_started).count();
                if (horizon_fast_path(1)) ++mesh_epoch;
            }

            const bool shifted_mesh = mesh_view != saved_mesh_view;
            // Far terrain starts at relief_start. During walking, retain the
            // depth raster across motion smaller than its projected pixel size.
            const double projection_step = walking_mesh && shifted_mesh
                ? relief_start / std::max(1.0, surface_focal()) : 0;
            const auto projected_shift = [&](double shift)
            {
                return projection_step > 0 ? std::round(shift / projection_step) * projection_step : shift;
            };
            const double east_shift = shifted_mesh ? projected_shift(walk_east) : 0;
            const double north_shift = shifted_mesh ? projected_shift(walk_north) : 0;
            const double sine_yaw = sin(azimuth), cosine_yaw = cos(azimuth);
            const double shift_x = east_shift * cosine_yaw - north_shift * sine_yaw;
            const double shift_z = east_shift * sine_yaw + north_shift * cosine_yaw;
            using ProjectionKey = decltype(std::make_tuple(mesh_epoch, azimuth, altitude,
                zoom, dispcx, dispcy, east_shift, north_shift, shared_surface, horizon_terrain_cpu_reference,
                performance_enabled(22), performance_enabled(24), performance_enabled(25), performance_enabled(26),
                bool(horizon_gpu_terrain_rasterization), horizon_terrain_gpu_reference, local_surface_revision));
            static std::optional<ProjectionKey> saved_projected_terrain_key;
            const bool retain_projection = horizon_fast_path(1) && performance_enabled(23) && !horizon_terrain_cpu_reference;
            std::optional<ProjectionKey> projected_terrain_key;
            if (retain_projection)
            {
                projected_terrain_key.emplace(mesh_epoch, azimuth, altitude, zoom, dispcx, dispcy, east_shift, north_shift, shared_surface,
                    horizon_terrain_cpu_reference, performance_enabled(22), performance_enabled(24),
                    performance_enabled(25), performance_enabled(26), bool(horizon_gpu_terrain_rasterization),
                    horizon_terrain_gpu_reference, surface_water ? local_surface_revision : 0u);
            }
            if (!retain_projection || !projected_terrain_valid || saved_projected_terrain_key != projected_terrain_key)
            {
                terrain_raster.reset(screen_w, static_cast<int>(dispcy * 2.0), performance_enabled(24));
                static std::vector<ProjectedTerrainVertex> projected;
                if (!performance_enabled(23)) std::vector<ProjectedTerrainVertex>().swap(projected);
                projected.assign(mesh.size(), {});
                static std::vector<std::array<double, 3>> camera_vertices;
                if (!performance_enabled(23)) std::vector<std::array<double, 3>>().swap(camera_vertices);
                std::array<bool, terrain_columns> visible_sectors;
                const double cos_alt = surface_cos_altitude(), sin_alt = surface_sin_altitude();
                if (!performance_enabled(22) || horizon_terrain_cpu_reference)
                {
                    visible_sectors.fill(true);
                    for (size_t vertex = 0; vertex < mesh.size(); ++vertex)
                    {
                        const HorizonTerrainVertex &source = mesh[vertex];
                        const double bearing = source.bearing - azimuth;
                        const double x = source.distance * sin(bearing) - shift_x;
                        const double north = source.distance * cos(bearing) - shift_z;
                        const double distance = shifted_mesh ? hypot(x, north) : source.distance;
                        double up;
                        if (shifted_mesh) up = source.elevation - surface_eye - surface_curvature() * distance * distance;
                        else if ((performance_enabled(25) && !horizon_terrain_cpu_reference)) up = terrain_up[vertex];
                        else
                        {
                            const double refraction = surface_bending * source.distance * source.distance;
                            up = source.elevation - surface_eye
                                - source.distance * source.distance / (2.0 * surface_radius) + refraction;
                        }
                        const double depth = up * sin_alt + north * cos_alt;
                        if (depth > 0.1)
                        {
                            ProjectedTerrainVertex &target = projected[vertex];
                            target.x = dispcx + x / depth * zoom * dispcx;
                            target.y = dispcy - (up * cos_alt - north * sin_alt) / depth * zoom * dispcx;
                            target.inverse_depth = 1.0 / depth;
                            target.distance_over_depth = distance / depth;
                        }
                    }
                }
                else
                {
                    camera_vertices.resize(mesh.size());
                    std::array<HorizonTerrainSector, terrain_columns> sectors;
                    const double horizontal = (dispcx + 2) / surface_focal();
                    const double vertical = (dispcy + 2) / surface_focal();
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        const double bearing = mesh[column].bearing - azimuth;
                        const double sine = sin(bearing), cosine = cos(bearing);
                        for (int row = 0; row < terrain_rows; ++row)
                        {
                            const size_t vertex = row * terrain_columns + column;
                            const HorizonTerrainVertex &source = mesh[vertex];
                            const double x = source.distance * sine - shift_x;
                            const double north = source.distance * cosine - shift_z;
                            double up;
                            if (shifted_mesh) up = source.elevation - surface_eye - surface_curvature() * (x*x + north*north);
                            else if ((performance_enabled(25) && !horizon_terrain_cpu_reference)) up = terrain_up[vertex];
                            else
                            {
                                const double refraction = surface_bending * source.distance * source.distance;
                                up = source.elevation - surface_eye
                                    - source.distance * source.distance / (2.0 * surface_radius) + refraction;
                            }
                            const double depth = up * sin_alt + north * cos_alt;
                            const double y = up * cos_alt - north * sin_alt;
                            camera_vertices[vertex] = {x, y, depth};
                            sectors[column].include(x, y, depth, horizontal, vertical);
                        }
                    }
                    for (int column = 0; column < terrain_columns; ++column)
                        visible_sectors[column] = !sectors[column].outside(sectors[(column + 1) % terrain_columns]);
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        if (!visible_sectors[column] && !visible_sectors[(column + terrain_columns - 1) % terrain_columns]) continue;
                        for (int row = 0; row < terrain_rows; ++row)
                        {
                            const size_t vertex = row * terrain_columns + column;
                            const auto &camera = camera_vertices[vertex];
                            const double depth = camera[2];
                            if (depth > .1)
                            {
                                auto &target = projected[vertex];
                                target.x = dispcx + camera[0] / depth * zoom * dispcx;
                                target.y = dispcy - camera[1] / depth * zoom * dispcx;
                                target.inverse_depth = 1.0 / depth;
                                const double north = (camera[2] * cos_alt - camera[1] * sin_alt);
                                const double distance = shifted_mesh ? hypot(camera[0], north) : mesh[vertex].distance;
                                target.distance_over_depth = distance / depth;
                            }
                        }
                    }
                }
                bool gpu_raster = false;
                #if horizon_gpu_terrain_rasterization
                gpu_raster = !horizon_terrain_gpu_reference;
                #endif
                static std::vector<ProjectedTerrainVertex> triangles;
                if (!performance_enabled(23)) std::vector<ProjectedTerrainVertex>().swap(triangles);
                triangles.clear();
                if (gpu_raster) triangles.reserve((terrain_rows - 1) * terrain_columns * 6);
                static std::vector<unsigned char> adaptive_cells;
                const bool adaptive = performance_enabled(26) && !horizon_terrain_cpu_reference
                    && performance_enabled(22) && !gpu_raster && !shifted_mesh;
                if (adaptive)
                {
                    adaptive_cells.assign((terrain_rows - 1) * terrain_columns, 0);
                    terrain_lod_stats.patches = adaptive_patches.size();
                    for (const auto& patch : adaptive_patches)
                    {
                        if (!patch.uniform || !visible_sectors[patch.column]
                            || !visible_sectors[(patch.column + 1) % terrain_columns]) continue;
                        double minimum_depth = std::numeric_limits<double>::infinity();
                        for (int dr = 0; dr <= 4; ++dr)
                            for (int dc = 0; dc <= 2; ++dc)
                                minimum_depth = fmin(minimum_depth, camera_vertices[(patch.row + dr) * terrain_columns
                                    + (patch.column + dc) % terrain_columns][2]);
                        if (!patch.error.within(zoom * dispcx, sin_alt, minimum_depth)) continue;
                        ++terrain_lod_stats.accepted_patches;
                        terrain_lod_stats.triangles_removed += 4;
                        constexpr int boundary[12][2] = {{0, 0}, {0, 1}, {0, 2}, {1, 2}, {2, 2}, {3, 2},
                            {4, 2}, {4, 1}, {4, 0}, {3, 0}, {2, 0}, {1, 0}};
                        const auto vertex = [&](int row, int column) -> const ProjectedTerrainVertex&
                        {
                            return projected[(patch.row + row) * terrain_columns + (patch.column + column) % terrain_columns];
                        };
                        const auto& middle = vertex(2, 1);
                        for (int edge = 0; edge < 12; ++edge)
                        {
                            const auto& a = vertex(boundary[edge][0], boundary[edge][1]);
                            const auto& b = vertex(boundary[(edge + 1) % 12][0], boundary[(edge + 1) % 12][1]);
                            terrain_raster.triangle(a, b, middle, performance_enabled(24));
                        }
                        for (int dr = 0; dr < 4; ++dr)
                            for (int dc = 0; dc < 2; ++dc)
                                adaptive_cells[(patch.row + dr) * terrain_columns + (patch.column + dc) % terrain_columns] = 1;
                    }
                }
                for (int row = 0; row < terrain_rows - 1; ++row)
                {
                    for (int column = 0; column < terrain_columns; ++column)
                    {
                        if (!visible_sectors[column] || (adaptive && adaptive_cells[row * terrain_columns + column])) continue;
                        const int next = (column + 1) % terrain_columns;
                        const auto &a = projected[row * terrain_columns + column];
                        const auto &b = projected[row * terrain_columns + next];
                        const auto &c = projected[(row + 1) * terrain_columns + column];
                        const auto &d = projected[(row + 1) * terrain_columns + next];
                        if (gpu_raster) triangles.insert(triangles.end(), {a, b, c, b, d, c});
                        else
                        {
                            terrain_raster.triangle(a, b, c, !horizon_terrain_cpu_reference && performance_enabled(24));
                            terrain_raster.triangle(b, d, c, !horizon_terrain_cpu_reference && performance_enabled(24));
                        }
                    }
                }
                if (gpu_raster && !rasterize_horizon_terrain_gpu(terrain_raster, triangles,
                    screen_w, static_cast<int>(dispcy * 2.0)))
                {
                    for (size_t index = 0; index < triangles.size(); index += 3)
                    {
                        terrain_raster.triangle(triangles[index], triangles[index + 1], triangles[index + 2],
                            !horizon_terrain_cpu_reference && performance_enabled(24));
                    }
                }
                if (surface_water)
                {
                    terrain_raster.clip_surface([&](double x, double y, double distance)
                    {
                        if (distance >= base_distance(x, y)) return false;
                        const auto [lat, lon] = ground_coord_at_depth(x, y, distance);
                        return surface.basin_at(lat, lon);
                    });
                }
                if (retain_projection) saved_projected_terrain_key = projected_terrain_key;
                projected_terrain_valid = retain_projection;
            }
            for (int x = 0; x < screen_w; ++x)
            {
                min_hz_y_at_x[x] = fmin(min_hz_y_at_x[x], terrain_raster.top_at(x));
                min_hz_y = fmin(min_hz_y, min_hz_y_at_x[x]);
            }
        }

        #if lavaworld_heat_shimmer
        if (show_terrain)
        {
            if (p && p->type == lavaworld)
            {
                double t_shim = ImGui::GetTime();
                double haze_h = fmin(dispcy * 0.35, 48.0 * zoom);
                if (haze_h > 3.0)
                {
                    // Standing optical thermal haze above horizon
                    int col_step = 4;
                    for (int ix = 0; ix < screen_w; ix += col_step)
                    {
                        double y_base = min_hz_y_at_x[ix];
                        if (y_base < -40.0 || y_base > dispcy * 2.0 + 40.0)
                        {
                            continue;
                        }

                        // Pure standing waves: stationary spatial nodes with temporal oscillation
                        double wave1 = sin(ix * 0.045 + 0.3) * sin(t_shim * 14.2);
                        double wave2 = cos(ix * 0.112 + 1.1) * cos(t_shim * 22.5);
                        double wave3 = sin(ix * 0.235 + 2.5) * sin(t_shim * 35.8);
                        double plume_var = 0.50 + 0.25 * wave1 + 0.15 * wave2 + 0.10 * wave3;
                        double cur_h = haze_h * fmax(0.2, plume_var);

                        double y_top = y_base - cur_h;
                        int shimmer_alpha = (int)(fmin(85.0, fmax(15.0, 52.0 * plume_var)));

                        ImU32 col_base = IM_COL32(255, 120, 25, shimmer_alpha);
                        ImU32 col_top = IM_COL32(230, 70, 10, 0);

                        ImGui::GetBackgroundDrawList()->AddRectFilledMultiColor(
                            ImVec2((float)ix, (float)y_top),
                            ImVec2((float)fmin(screen_w, ix + col_step), (float)y_base),
                            col_top, col_top, col_base, col_base
                        );
                    }

                    // Vertical convective mirage ribbons (rising heat plumes)
                    int num_ribbons = 48;
                    for (int ri = 0; ri < num_ribbons; ri++)
                    {
                        uint32_t rhash = (uint32_t)(ri * 2654435761u + (whereami >= 0 ? whereami * 1013904223u : 0));
                        double u_x = (double)(rhash & 0x7FFF) / 32767.0;
                        double u_h = (double)((rhash >> 15) & 0x7FFF) / 32767.0;

                        double rx_base = u_x * (screen_w - 1);
                        int ix_base = (int)fmax(0.0, fmin((double)(screen_w - 1), rx_base));
                        double ry_base = min_hz_y_at_x[ix_base];
                        if (ry_base < -40.0 || ry_base > dispcy * 2.0 + 40.0)
                        {
                            continue;
                        }

                        double ribbon_h = haze_h * (0.8 + 1.2 * u_h);
                        int num_seg = 8;
                        double dy_seg = ribbon_h / (double)num_seg;

                        ImVec2 p_prev((float)rx_base, (float)ry_base);
                        for (int si = 1; si <= num_seg; si++)
                        {
                            double y_curr = ry_base - si * dy_seg;
                            double h_frac = (double)si / (double)num_seg;

                            // Convective motion: phase moves upward
                            double flutter = sin((ry_base - y_curr) * 0.16 - t_shim * 18.0 + ri * 0.7) * (2.2 + 3.0 * h_frac);
                            double x_curr = rx_base + flutter;

                            int r_alpha = (int)(fmax(0.0, (1.0 - h_frac)) * (75.0 + 35.0 * sin(t_shim * 12.0 + ri)));
                            ImU32 ribbon_col = IM_COL32(255, 145, 40, r_alpha);

                            ImVec2 p_curr((float)x_curr, (float)y_curr);
                            ImGui::GetBackgroundDrawList()->AddLine(p_prev, p_curr, ribbon_col, 1.8f);
                            p_prev = p_curr;
                        }
                    }
                }
            }
        }
        #endif

        const int ground_height = static_cast<int>(dispcy * 2.0);
        constexpr int refinement_rate = 20;
        const double top_north = surface_cos_altitude() - dispcy / surface_focal() * surface_sin_altitude();
        const double bottom_north = surface_cos_altitude() + dispcy / surface_focal() * surface_sin_altitude();
        const bool bounded_ground = performance_enabled(29) && !horizon_terrain_cpu_reference
            && terrain_mesh && !faded && map && map->is_complete() && screen_w > 0 && ground_height > 0
            && surface_cos_altitude() >= 0 && top_north > 0 && bottom_north > 0;
        static std::vector<int> bounded_base_top, ground_coverage_top;
        int first_ground = ground_height;
        if (bounded_ground)
        {
            bounded_base_top.resize(screen_w);
            ground_coverage_top.resize(screen_w);
            for (int x = 0; x < screen_w; ++x)
            {
                int first = 0, last = ground_height;
                if (std::isfinite(base_distance(x + .5, .5))) last = 0;
                else if (!std::isfinite(base_distance(x + .5, ground_height - .5))) first = last;
                while (first < last)
                {
                    const int middle = (first + last) / 2;
                    if (std::isfinite(base_distance(x + .5, middle + .5))) last = middle;
                    else first = middle + 1;
                }
                bounded_base_top[x] = first;
                ground_coverage_top[x] = std::min(first, terrain_raster.top_at(x));
                first_ground = std::min(first_ground, ground_coverage_top[x]);
            }
            if (first_ground == ground_height) reset_horizon_ground_gpu_stats();
        }

        const bool ground_detail_active = TEXTURED_GROUND && !horizon_ground_detail_reference
            && p && !gaseous && cel->type != lavaworld && map && map->is_complete();
        const bool draw_mapped_ground = !mapped_skyline && !faded && (paint_biomes || haze.active() || ground_detail_active)
            && (!bounded_ground || first_ground < ground_height);
        if (draw_mapped_ground)
        {
            ImDrawList *ground = ImGui::GetBackgroundDrawList();
            const auto ground_setup_start = std::chrono::steady_clock::now();
            std::vector<HorizonGroundRect> gpu_rectangles;
            bool gpu_ground = false;
            #if horizon_gpu_ground_painting
            // In this domain base-surface coverage is monotonic down each column.
            // Other views retain the reference painter, including views past the nadir.
            if (map && map->is_complete() && (!paint_biomes
                || (surface_cos_altitude() >= 0 && top_north > 0 && bottom_north > 0))
                && !horizon_ground_gpu_reference)
            {
                std::vector<int> local_base_top;
                auto& base_top = bounded_ground ? bounded_base_top : local_base_top;
                if (!bounded_ground) base_top.assign(screen_w, 0);
                if (terrain_mesh && !bounded_ground)
                {
                    for (int x = 0; x < screen_w; ++x)
                    {
                        int first = 0, last = ground_height;
                        while (first < last)
                        {
                            const int middle = (first + last) / 2;
                            if (std::isfinite(base_distance(x + 0.5, middle + 0.5))) last = middle;
                            else first = middle + 1;
                        }
                        base_top[x] = first;
                    }
                }
                HorizonGroundHaze gpu_haze;
                if (haze.active())
                {
                    const ImU32 airlight = IM_COL32(haze.light[0], haze.light[1], haze.light[2], 255);
                    const int shifts[] = {IM_COL32_R_SHIFT, IM_COL32_G_SHIFT, IM_COL32_B_SHIFT};
                    for (int channel = 0; channel < 3; ++channel)
                    {
                        gpu_haze.extinction[channel] = static_cast<float>(haze.extinction[channel]);
                        gpu_haze.light[channel] = ((airlight >> shifts[channel]) & 255) / 255.0f;
                    }
                    gpu_haze.camera = {static_cast<float>(dispcx), static_cast<float>(dispcy),
                        static_cast<float>(surface_focal()), static_cast<float>(surface_sin_altitude())};
                    gpu_haze.surface = {static_cast<float>(surface_cos_altitude()), static_cast<float>(surface_curvature()),
                        static_cast<float>(surface_eye), static_cast<float>(surface_range)};
                }
                gpu_haze.camera = {static_cast<float>(dispcx), static_cast<float>(dispcy),
                    static_cast<float>(surface_focal()), static_cast<float>(surface_sin_altitude())};
                gpu_haze.surface = {static_cast<float>(surface_cos_altitude()), static_cast<float>(surface_curvature()),
                    static_cast<float>(surface_eye), static_cast<float>(surface_range)};
                HorizonGroundDetail detail;
                detail.active = ground_detail_active;
                if (detail.active)
                {
                    const double cl = cos(viewer_lat), sl = sin(viewer_lat), co = cos(viewer_lon), so = sin(viewer_lon);
                    const std::array<double, 3> position = {cl*co, sl, cl*so};
                    const std::array<double, 3> east = {-so, 0, co}, north = {-sl*co, cl, -sl*so};
                    int a = 0, b = 1;
                    if (fabs(position[1]) >= std::max(fabs(position[0]), fabs(position[2]))) b = 2;
                    else if (fabs(position[0]) > fabs(position[2])) a = 2;
                    const double ca = cos(azimuth), sa = sin(azimuth);
                    const double phase = (cel->texture_seed() & 65535)/65536.0;
                    detail.origin = {float(std::remainder(position[a]*surface_radius/8, 1.0)+phase),
                        float(std::remainder(position[b]*surface_radius/8, 1.0)+phase*.73), 1, 0};
                    detail.basis = {float(east[a]*ca-north[a]*sa), float(east[b]*ca-north[b]*sa),
                        float(east[a]*sa+north[a]*ca), float(east[b]*sa+north[b]*ca)};
                    detail.material = ground_detail_material(p->get_surface_pressure()*inv_oneatm,
                        p->simulated_land_plants_allowed() && (p->vegetation_r || p->vegetation_g || p->vegetation_b));
                }
                gpu_ground = prepare_horizon_ground_gpu(screen_w, ground_height, terrain_raster.distances(),
                    min_hz_y_at_x, base_top, terrain_mesh, gpu_haze, detail);
            }
            #endif
            const auto ground_paint_start = std::chrono::steady_clock::now();
            precipitation_stats.ground_setup_milliseconds = std::chrono::duration<double, std::milli>(
                ground_paint_start - ground_setup_start).count();
            RGB3 uniform_source;
            const double source_reach = mapped_skyline ? std::min(2000000.0, surface_radius * .5)
                : terrain_mesh ? std::max(surface_range,
                    fmin(fmax(60000.0, surface_range * 8.0), surface_radius * .15)) : surface_range;
            const bool uniform_lit_source = horizon_fast_path(2) && gpu_ground && paint_biomes
                && map->color_within_cap(viewer_lat, viewer_lon,
                    source_reach / surface_radius + (surface_biomes ? biome_angle : 0) + 1e-8, uniform_source, true);
            const auto uniform_source_color = [&]()
            {
                return lit_surface_color(uniform_source);
            };
            const auto paint_uniform_source = [&]()
            {
                const double first = *std::min_element(min_hz_y_at_x.begin(), min_hz_y_at_x.end());
                const int top = first >= ground_height ? ground_height : std::max(0, static_cast<int>(floor(first)));
                if (top < ground_height) gpu_rectangles.push_back({0, top, screen_w, ground_height, uniform_source_color()});
            };
            // Retain completed base painting independently of animated waves/scenery.
            // Small walking steps can retain colors on a dry or uniform surface.
            // Physical and lighting edits invalidate the painting.
            struct PaintedGroundRect { ImVec2 low, high; ImU32 color; };
            static std::vector<PaintedGroundRect> saved_cpu_rectangles;
            static std::vector<HorizonGroundRect> saved_gpu_rectangles;
            static double painted_latitude = 0, painted_longitude = 0;
            static double full_ground_paint_ms = 0;
            static std::array<std::array<bool, 256>, 3> painted_channels{};
            static std::array<double, 3> painted_light{};
            const auto remember_channels = [&](const RGB3& color)
            {
                painted_channels[0][color.r] = painted_channels[1][color.g] = painted_channels[2][color.b] = true;
            };
            std::vector<double> ground_inputs =
            {
                double(whereami), double(cel->type), double(map ? map->gen : 0), double(gpu_ground),
                0, 0, surface_eye, surface_radius, surface_range, surface_lift,
                azimuth, altitude, zoom, dispcx, dispcy, double(paint_biomes ? 0 : unveiled_terraincol),
                255,
                double(paint_biomes), double(surface_biomes), double(terrain_mesh), double(gaseous && dragging),
                double(redlight_mode), double(show_terrain), double(horizon_terrain_cpu_reference),
                double(horizon_ground_gpu_reference), double(shared_surface), double(generating_fic_texture),
                double(p->has_water), p->m_bump_scale, double(p->vegetation_r), double(p->vegetation_g),
                double(p->vegetation_b), double(performance_enabled(29)), double(performance_enabled(37))
            };
            // Only channels present in this painting can change its displayed colors.
            bool same_lighting = true;
            for (int channel = 0; channel < 3; ++channel)
            {
                if (ground_light[channel] == painted_light[channel]) continue;
                for (int value = 0; value < 256; ++value)
                    if (painted_channels[channel][value] && int(fmin(255, value * painted_light[channel]))
                        != int(fmin(255, value * ground_light[channel]))) same_lighting = false;
            }
            if (uniform_lit_source)
            {
                // The shader supplies current haze; only this single source
                // color changes with illumination, with no atlas resampling.
                same_lighting = true;
                ground_inputs[16] = ground_inputs[21] = 0;
            }
            // Ground bearings already use the observer's local north. The
            // celestial-frame correction rotates the sky, not this painting.
            ground_inputs.push_back(surface_uniform_reference);
            for (bool reference : performance_reference) ground_inputs.push_back(reference);
            ground_inputs.push_back(uniform_lit_source);
            ground_inputs.push_back(surface_water);
            ground_inputs.push_back(shore_displacement);
            ground_inputs.push_back(double(local_phase_revision));
            ground_inputs.push_back(calibrated_skyline);
            auto sample_inputs = ground_inputs;
            // These fields describe shading only. Pixel coordinates and source colors
            // remain valid while the scene is relit.
            sample_inputs[15] = sample_inputs[16] = sample_inputs[21] = 0;
            auto sample_key = std::make_tuple(cel, map, viewer_lat, viewer_lon,
                p && surface.surface_life_allowed(), std::move(sample_inputs));
            static decltype(sample_key) saved_sample_key;
            const bool retain_samples = paint_biomes && map && map->is_complete() && !generating_fic_texture;
            use_ground_pixels = retain_samples;
            if (!retain_samples || sample_key != saved_sample_key)
            {
                if (++ground_pixel_generation == 0)
                {
                    ground_pixels.clear();
                    ground_pixel_generation = 1;
                }
                saved_sample_key = std::move(sample_key);
            }

            if (!uniform_lit_source)
            {
                ground_inputs.insert(ground_inputs.end(), haze.extinction.begin(), haze.extinction.end());
                for (double light : haze.light) ground_inputs.push_back(std::clamp(int(light), 0, 255));
            }
            const bool motion_sampling = horizon_motion_ground_sampling && camera_moving
                && std::isfinite(horizon_ground_motion_budget_ms) && screen_w >= 800 && ground_height >= 450
                && horizon_quality.limit_motion_detail();
            const int shore_stride = gpu_ground && surface_water && camera_moving && !horizon_terrain_cpu_reference
                ? std::max(horizon_quality.shore_stride(), motion_sampling ? 2 : 1) : 1;
            ground_inputs.push_back(shore_stride);
            ground_inputs.push_back(1); // Base-color sample stride; masks and haze stay at full resolution.
            auto ground_key = std::make_tuple(cel, map, std::move(ground_inputs));
            static decltype(ground_key) saved_ground_key;
            static bool ground_cache_valid = false;
            const double latitude_step = viewer_lat - painted_latitude;
            const double longitude_step = std::remainder(viewer_lon - painted_longitude, 2 * _pi);
            const double travel = ground_cache_valid ? surface_radius * hypot(latitude_step,
                cos((viewer_lat + painted_latitude) * .5) * longitude_step) : INFINITY;
            // Refresh after two metres of accumulated Home/End travel. Near a pole,
            // retain exact positions because the north/east basis turns rapidly.
            // A shoreline can be anywhere in the visible footprint, even when
            // the observer's immediate surroundings are uniform.
            const double reuse_reach = surface_water ? source_reach + 2.0 : 100.0;
            // An unchanged observer can reuse the exact painting even at a color
            // or material boundary. Certify a neighborhood only after actual travel.
            bool position_reusable = latitude_step == 0 && longitude_step == 0;
            if (!position_reusable && !calibrated_skyline && travel < std::min(2.0, surface_radius * .001)
                && fabs(viewer_lat) < half_pi - .001)
            {
                SurfaceSampler::Sample boundary_sample;
                position_reusable = !paint_biomes || surface.uniform_sample(viewer_lat, viewer_lon,
                    reuse_reach / surface_radius + 1e-10, boundary_sample);
            }
            int ground_stride = 1;
            const bool same_ground = ground_cache_valid
                && std::get<0>(ground_key) == std::get<0>(saved_ground_key)
                && std::get<1>(ground_key) == std::get<1>(saved_ground_key);
            const auto& old_view = std::get<2>(saved_ground_key);
            const auto& new_view = std::get<2>(ground_key);
            const bool view_moving = same_ground && old_view.size() == new_view.size()
                && old_view[3] == 1 && old_view[13] == new_view[13] && old_view[14] == new_view[14]
                && (!position_reusable || old_view[10] != new_view[10] || old_view[11] != new_view[11] || old_view[12] != new_view[12]);
            if (horizon_motion_ground_sampling && gpu_ground && paint_biomes && !surface_water && view_moving
                && full_ground_paint_ms > horizon_ground_motion_budget_ms)
                ground_stride = 2;
            if (gpu_ground && paint_biomes && !horizon_terrain_cpu_reference && camera_moving)
                ground_stride = std::max(ground_stride, horizon_quality.ground_stride());
            if (surface_water && shore_stride > 1 && motion_sampling)
                ground_stride = std::max(ground_stride, 2);
            std::get<2>(ground_key).back() = ground_stride;
            struct GroundPreviewTile
            {
                int left, top, right, bottom;
                std::vector<HorizonGroundRect> colors;
            };
            static std::vector<GroundPreviewTile> preview_tiles;
            static size_t refined_tiles = 0;
            static decltype(ground_key) preview_key;
            static double preview_latitude = 0, preview_longitude = 0;
            static bool paced_preview = false;
            static std::array<double, 3> preview_light{};
            static auto previous_position = std::make_tuple(cel, map, map ? map->gen : 0u, viewer_lat, viewer_lon);
            const auto position = std::make_tuple(cel, map, map ? map->gen : 0u, viewer_lat, viewer_lon);
            const double walk_distance = surface_radius * hypot(viewer_lat - std::get<3>(previous_position),
                cos(viewer_lat) * std::remainder(viewer_lon - std::get<4>(previous_position), 2 * _pi));
            const bool walking = std::get<0>(previous_position) == cel && std::get<1>(previous_position) == map
                && std::get<2>(previous_position) == std::get<2>(position) && walk_distance > 0
                && (walk_distance <= 5 || walking_input);
            previous_position = position;
            const bool preview_allowed = horizon_motion_ground_sampling && gpu_ground && retain_samples
                && !uniform_lit_source && !horizon_terrain_cpu_reference;
            const bool use_motion_budget = std::isfinite(horizon_ground_motion_budget_ms);
            const bool large_view = screen_w >= 800 && ground_height >= 450;
            const bool cold_preview = !same_ground && preview_tiles.empty() && use_motion_budget && large_view;
            // A preview can finish without a single full-paint timing. A wide,
            // mixed wet surface still uses the preview while the viewer walks.
            const bool moving_preview = walking && !position_reusable && use_motion_budget
                && ((surface_water && large_view) || full_ground_paint_ms > horizon_ground_motion_budget_ms
                    || horizon_quality.ground_stride() > 1);
            const bool panning_preview = motion_sampling && surface_water && !walking;
            const bool same_preview_view = !preview_tiles.empty()
                && std::get<0>(preview_key) == cel && std::get<1>(preview_key) == map
                && preview_latitude == viewer_lat && preview_longitude == viewer_lon;
            // Keep a preview when paint inputs change at a stable camera position.
            const bool refresh_preview = paced_preview && same_preview_view && !camera_moving && preview_key != ground_key;
            const bool start_preview = preview_allowed && (cold_preview || moving_preview || panning_preview || refresh_preview);
            const bool continue_preview = preview_allowed && !camera_moving && same_preview_view && preview_key == ground_key;
            if (!start_preview && !continue_preview) preview_tiles.clear();
            const auto& paint_light = continue_preview ? preview_light : ground_light;
            const auto shade_ground = [&](const RGB3& color) { return surface_color_with_light(color, paint_light); };
            precipitation_stats.ground_sample_stride = ground_stride;
            const bool reuse_ground = ground_cache_valid && position_reusable && same_lighting && ground_key == saved_ground_key;
            const char* cache_reason = "first painting";
            if (ground_cache_valid)
            {
                cache_reason = !position_reusable ? "travel" : "surface/lighting";
                if (std::get<0>(ground_key) != std::get<0>(saved_ground_key)
                    || std::get<1>(ground_key) != std::get<1>(saved_ground_key)) cache_reason = "world/map";
                else
                {
                    const auto& old = std::get<2>(saved_ground_key);
                    const auto& current = std::get<2>(ground_key);
                    if (old.size() == current.size())
                    {
                        if (old[3] != current[3]) cache_reason = "GPU path";
                        else if (!std::equal(old.begin() + 34, old.end(), current.begin() + 34)) cache_reason = "lighting/settings";
                    }
                }
            }
            if (ground_cache_valid && !same_lighting) cache_reason = "lighting";
            if (ground_stride > 1) cache_reason = horizon_quality.ground_stride() > 1 ? "frame budget" : "panning";
            else if (ground_cache_valid && std::get<2>(saved_ground_key).back() > 1) cache_reason = "refining";
            precipitation_stats.ground_cache_reason = reuse_ground ? "reused" : cache_reason;
            precipitation_stats.ground_cache_active = true;
            precipitation_stats.ground_cache_hit = reuse_ground;
            bool retain_ground = true;
            const auto paint_ground_rect = [&](ImVec2 low, ImVec2 high, ImU32 color)
            {
                ground->AddRectFilled(low, high, color);
                if (continue_preview || saved_cpu_rectangles.size() < 1048576)
                    saved_cpu_rectangles.push_back({low, high, color});
                else retain_ground = false;
            };
            const auto gpu_tile_color = [&](int left, int top, int right, int bottom, RGB3 &color, bool nearby = false)
            {
                if (mapped_skyline) return false;
                double near_distance = surface_range, far_distance = nearby ? 0 : surface_range;
                if (terrain_mesh)
                {
                    const auto &depths = terrain_raster.distances();
                    for (int y = top; y < bottom; ++y)
                    {
                        for (int x = left; x < right; ++x)
                        {
                            const float distance = depths[static_cast<size_t>(y) * screen_w + x];
                            if (distance > 0)
                            {
                                near_distance = fmin(near_distance, distance);
                                far_distance = fmax(far_distance, distance);
                            }
                        }
                    }
                }
                const double closest_x = std::clamp(static_cast<double>(dispcx), left + 0.5, right - 0.5);
                const double farthest_x = fabs(left + 0.5 - dispcx) > fabs(right - 0.5 - dispcx)
                    ? left + 0.5 : right - 0.5;
                const double nearest_base = base_distance(closest_x, bottom - 0.5);
                const double farthest_base = base_distance(farthest_x, top + 0.5);
                if (std::isfinite(nearest_base)) near_distance = fmin(near_distance, nearest_base);
                if (std::isfinite(farthest_base))
                    far_distance = nearby ? fmax(far_distance, farthest_base) : fmin(far_distance, farthest_base);
                else if (nearby) far_distance = surface_range;
                if (far_distance < near_distance) return false;
                if (haze.active() && haze.transmission(near_distance, 0) < .5 / 255)
                {
                    // Subpixel source contrast cannot affect the displayed result.
                    color = RGB3(0, 0, 0);
                    remember_channels(color);
                    return true;
                }
                double low_bearing = 10, high_bearing = -10;
                for (double x : {left + 0.5, right - 0.5})
                {
                    for (double y : {top + 0.5, bottom - 0.5})
                    {
                        const double north = surface_cos_altitude() - (dispcy - y) / surface_focal() * surface_sin_altitude();
                        const double bearing = atan2((x - dispcx) / surface_focal(), north);
                        low_bearing = fmin(low_bearing, bearing);
                        high_bearing = fmax(high_bearing, bearing);
                    }
                }
                // A radial segment plus a bearing arc encloses every reference lookup.
                // Include the entire noise displacement, rather than dropping coastal detail.
                const double footprint_angle = (0.5 * (far_distance - near_distance)
                    + far_distance * 0.5 * (high_bearing - low_bearing)) / surface_radius + 1.0e-10;
                const double angle = footprint_angle + (surface_biomes ? biome_angle : 0.0);
                const auto center = surface_coord(0.5 * (near_distance + far_distance),
                    azimuth + 0.5 * (low_bearing + high_bearing));
                bool uniform = map->color_within_cap(center.first, center.second, angle, color, true);
                if (!uniform && surface_biomes && footprint_angle >= 0)
                {
                    // The full displacement bound does not shrink with tile size.
                    // Around a displaced center, the Jacobian instead bounds just
                    // this footprint, certifying small tiles close to biome edges.
                    const double minimum_radius = surface_radius - SurfaceBiomes::maximum_displacement(shore_displacement);
                    const double chord = 2 * surface_radius * sin(std::min(_pi, footprint_angle) * .5)
                        * (1 + 3 * SurfaceBiomes::gradient_bound(shore_displacement));
                    const double displaced_angle = minimum_radius > 0
                        ? 2 * asin(std::min(1.0, chord / (2 * minimum_radius))) + 1e-10 : _pi;
                    if (displaced_angle < angle)
                    {
                        const auto displaced = biome_field.coordinates(surface_radius, center.first, center.second, shore_displacement);
                        uniform = map->color_within_cap(displaced.first, displaced.second, displaced_angle, color, true);
                    }
                }
                if (uniform) remember_channels(color);
                return uniform;
            };
            const auto ground_color = [&](double x, double y)
            {
                const double distance = visible_distance(x, y);
                if (terrain_mesh && !std::isfinite(distance))
                {
                    return static_cast<ImU32>(0);
                }
                ImU32 color = unveiled_terraincol;
                if (paint_biomes)
                {
                    const auto coord = ground_coord_at_depth(x, y, distance);
                    const RGB3 sample = surface_sample(coord.first, coord.second);
                    remember_channels(sample);
                    color = shade_ground(sample);
                }
                return pressure_haze_color(haze, color, std::isfinite(distance) ? distance : surface_range);
            };
            const size_t pixel_count = static_cast<size_t>(screen_w) * ground_height;
            const auto sample_ground_pixel = [&](int x, int y) -> const GroundPixel&
            {
                if (ground_pixels.size() != pixel_count) ground_pixels.resize(pixel_count);
                auto& pixel = ground_pixels[static_cast<size_t>(y) * screen_w + x];
                if (pixel.generation != ground_pixel_generation)
                {
                    pixel.generation = ground_pixel_generation;
                    pixel.depth = visible_distance(x + 0.5, y + 0.5);
                    if (!terrain_mesh || std::isfinite(pixel.depth))
                    {
                        const auto coord = ground_coord_at_depth(x + 0.5, y + 0.5, pixel.depth);
                        const auto sample = surface.sample(coord.first, coord.second);
                        pixel.color = sample.color;
                        pixel.water = sample.water;
                        pixel.ice = sample.material == SurfaceMaterial::ice;
                        ++precipitation_stats.ground_pixel_samples;
                    }
                }
                return pixel;
            };
            const bool soften_water = surface_water && retain_samples && ground_stride == 1 && shore_stride == 1;
            constexpr int blur_radius = 6;
            const auto filtered_water_color = [&](int x, int y, const GroundPixel& pixel)
            {
                const auto& color = pixel.color;
                if (!pixel.water && !pixel.ice) return color;
                // Approximate scattering with a sparse screen-space filter of
                // cached samples. Keep material tags and the silhouette exact.
                constexpr int half_radius = blur_radius / 2;
                constexpr int taps[][3] =
                {
                    {-blur_radius, 0, 1}, {blur_radius, 0, 1}, {0, -blur_radius, 1}, {0, blur_radius, 1},
                    {-half_radius, -half_radius, 2}, {half_radius, -half_radius, 2},
                    {-half_radius, half_radius, 2}, {half_radius, half_radius, 2}
                };
                int red = 4 * color.r, green = 4 * color.g, blue = 4 * color.b, weight = 4;
                for (const auto& tap : taps)
                {
                    const int nx = x + tap[0], ny = y + tap[1];
                    if (nx < 0 || nx >= screen_w || ny < 0 || ny >= ground_height
                        || ny + 0.5 < min_hz_y_at_x[nx]) continue;
                    const auto& neighbor = sample_ground_pixel(nx, ny);
                    if ((terrain_mesh && !std::isfinite(neighbor.depth)) || (!neighbor.water && !neighbor.ice)) continue;
                    red += tap[2] * neighbor.color.r;
                    green += tap[2] * neighbor.color.g;
                    blue += tap[2] * neighbor.color.b;
                    weight += tap[2];
                }
                return RGB3((red + weight / 2) / weight, (green + weight / 2) / weight, (blue + weight / 2) / weight);
            };
            const auto ground_pixel_color = [&](int x, int y)
            {
                if (!retain_samples) return ground_color(x + 0.5, y + 0.5);
                const auto& pixel = sample_ground_pixel(x, y);
                if (terrain_mesh && !std::isfinite(pixel.depth)) return static_cast<ImU32>(0);
                const RGB3 color = soften_water ? filtered_water_color(x, y, pixel) : pixel.color;
                remember_channels(color);
                return pressure_haze_color(haze, shade_ground(color),
                    std::isfinite(pixel.depth) ? pixel.depth : surface_range);
            };
            const auto tile_has_water_blend = [&](int left, int top, int right, int bottom)
            {
                for (int y = top; y < bottom; ++y)
                {
                    for (int x = left; x < right; ++x)
                    {
                        if (y + 0.5 < min_hz_y_at_x[x]) continue;
                        const auto& pixel = sample_ground_pixel(x, y);
                        if ((terrain_mesh && !std::isfinite(pixel.depth)) || (!pixel.water && !pixel.ice)) continue;
                        const RGB3 blended = filtered_water_color(x, y, pixel);
                        if (blended.r != pixel.color.r || blended.g != pixel.color.g || blended.b != pixel.color.b) return true;
                    }
                }
                return false;
            };
            const auto sampled_gpu_tile = [&](int left, int top, int right, int bottom)
            {
                const auto coord = ground_coord((left + right) * .5, (top + bottom) * .5);
                const RGB3 sample = surface_sample(coord.first, coord.second);
                remember_channels(sample);
                gpu_rectangles.push_back({left, top, right, bottom,
                    shade_ground(sample)});
            };
            const auto paint_wet_tile = [&](std::vector<HorizonGroundRect>& rectangles, int left, int top, int right, int bottom)
            {
                const int center_x = (left + right) / 2;
                const double center_y = std::max(double((top + bottom) / 2), std::ceil(min_hz_y_at_x[center_x] - .5));
                if (center_y < bottom)
                {
                    const auto& center = sample_ground_pixel(center_x, center_y);
                    if (!terrain_mesh || std::isfinite(center.depth))
                    {
                        bool crosses_relief = false;
                        if (terrain_mesh && (center.water || center.ice))
                        {
                            // A flat preview color is safe on level ground. Resolve
                            // basin-colored tiles that also cover raised terrain.
                            const auto& depths = terrain_raster.distances();
                            for (int y = top; y < bottom && !crosses_relief; ++y)
                            {
                                for (int x = left; x < right; ++x)
                                {
                                    const float depth = depths[static_cast<size_t>(y) * screen_w + x];
                                    if (depth > 0 && depth < base_distance(x + .5, y + .5))
                                    {
                                        crosses_relief = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (!crosses_relief)
                        {
                            remember_channels(center.color);
                            rectangles.push_back({left, top, right, bottom, shade_ground(center.color)});
                            return;
                        }
                    }
                }
                for (int y = top; y < bottom; ++y)
                {
                    int run_left = left;
                    ImU32 previous = 0;
                    for (int x = left; x <= right; ++x)
                    {
                        ImU32 color = 0;
                        if (x < right && y + .5 >= min_hz_y_at_x[x])
                        {
                            const auto& pixel = sample_ground_pixel(x, y);
                            if (!terrain_mesh || std::isfinite(pixel.depth))
                            {
                                remember_channels(pixel.color);
                                color = shade_ground(pixel.color);
                            }
                        }
                        if (color != previous)
                        {
                            if (previous) rectangles.push_back({run_left, y, x, y + 1, previous});
                            run_left = x;
                            previous = color;
                        }
                    }
                }
            };
            // Subdivide map boundaries while drawing uniform regions as large patches.
            const auto patch = [&](const auto &self, int left, int top, int right, int bottom) -> void
            {
                double horizon_min = 1e9, horizon_max = -1e9;
                int coverage_min = ground_height;
                for (int x = left; x < right; ++x)
                {
                    horizon_min = fmin(horizon_min, min_hz_y_at_x[x]);
                    horizon_max = fmax(horizon_max, min_hz_y_at_x[x]);
                    if (bounded_ground) coverage_min = std::min(coverage_min, ground_coverage_top[x]);
                }
                if (bottom <= horizon_min || (bounded_ground && bottom <= coverage_min))
                {
                    return;
                }
                const bool small = right - left <= ground_stride && bottom - top <= ground_stride;
                bool pixel_sampling = surface_water && paint_biomes;
                #if distant_biome_pixel_sampling
                if (!pixel_sampling && !small)
                {
                    // Include raised terrain and ground beyond a quarter of the horizon range.
                    // Checking each column catches a horizon crossing inside a tile.
                    const double far_start = surface_range * 0.25;
                    for (int x = left; x < right; ++x)
                    {
                        if (top < base_horizon_y_at_x[x] + 32.0
                            || base_distance(x + 0.5, top + 0.5) >= far_start
                            || base_distance(x + 0.5, bottom - 0.5) >= far_start)
                        {
                            pixel_sampling = true;
                            break;
                        }
                    }
                }
                #endif
                if (pixel_sampling)
                {
                    RGB3 tile_color;
                    // A uniform tile also covers the filter taps at its edges.
                    const int padding = soften_water ? blur_radius : 0;
                    if (gpu_ground && gpu_tile_color(std::max(0, left - padding), std::max(0, top - padding),
                        std::min(screen_w, right + padding), std::min(ground_height, bottom + padding), tile_color, surface_water))
                    {
                        remember_channels(tile_color);
                        gpu_rectangles.push_back({left, top, right, bottom,
                            shade_ground(tile_color)});
                        return;
                    }
                    if (gpu_ground && right - left > 4 && bottom - top > 4)
                    {
                        // A failed large cap can contain many smaller constant
                        // regions. Certify those before sampling every pixel.
                        const int mid_x = (left + right) / 2, mid_y = (top + bottom) / 2;
                        self(self, left, top, mid_x, mid_y);
                        self(self, mid_x, top, right, mid_y);
                        self(self, left, mid_y, mid_x, bottom);
                        self(self, mid_x, mid_y, right, bottom);
                        return;
                    }
                    // Land and sky around a uniform tile can defeat the padded
                    // check without contributing any color to the water filter.
                    if (gpu_ground && soften_water && gpu_tile_color(left, top, right, bottom, tile_color, true)
                        && !tile_has_water_blend(left, top, right, bottom))
                    {
                        gpu_rectangles.push_back({left, top, right, bottom, shade_ground(tile_color)});
                        return;
                    }
                    const double distant_shore_start = terrain_mesh ? std::min(120.0, relief_start) : 120.0;
                    const int stride = shore_stride > 1 && top >= horizon_max
                        && surface_cos_altitude() >= 0 && top_north > 0 && bottom_north > 0
                        && base_distance(std::clamp<double>(dispcx, left + .5, right - .5), bottom - .5)
                            >= distant_shore_start
                        ? shore_stride : ground_stride;
                    if (stride > 1 && gpu_ground)
                    {
                        for (int y = top; y < bottom; y += stride)
                        {
                            for (int x = left; x < right; x += stride)
                            {
                                const int end_x = std::min(right, x + stride), end_y = std::min(bottom, y + stride);
                                if (surface_water) paint_wet_tile(gpu_rectangles, x, y, end_x, end_y);
                                else sampled_gpu_tile(x, y, end_x, end_y);
                            }
                        }
                        return;
                    }
                    // Sample every pixel, then merge equal colors into horizontal runs.
                    for (int y = top; y < bottom; ++y)
                    {
                        int run_left = left;
                        ImU32 previous = 0;
                        for (int x = left; x <= right; ++x)
                        {
                            const ImU32 current = x < right && y + 0.5 >= min_hz_y_at_x[x]
                                ? ground_pixel_color(x, y) : 0;
                            if (current != previous)
                            {
                                if (previous & IM_COL32_A_MASK)
                                {
                                    paint_ground_rect(ImVec2(run_left, y), ImVec2(x, y + 1), previous);
                                }
                                run_left = x;
                                previous = current;
                            }
                        }
                    }
                    return;
                }
                // Certify nearby map colors before testing shaded corners. The GPU
                // supplies exact coverage and optional distance haze without splitting
                // constant source regions into individual CPU-painted pixels.
                if (ground_stride > 1 && small)
                {
                    sampled_gpu_tile(left, top, right, bottom);
                    return;
                }
                RGB3 nearby_color;
                if (gpu_ground && gpu_tile_color(left, top, right, bottom, nearby_color, true))
                {
                    remember_channels(nearby_color);
                    gpu_rectangles.push_back({left, top, right, bottom,
                        shade_ground(nearby_color)});
                    return;
                }
                const ImU32 color = ground_color((left + right) * 0.5, (top + bottom) * 0.5);
                const bool uniform = top >= horizon_max
                    && color == ground_color(left + 0.5, top + 0.5)
                    && color == ground_color(right - 0.5, top + 0.5)
                    && color == ground_color(left + 0.5, bottom - 0.5)
                    && color == ground_color(right - 0.5, bottom - 0.5);
                if (small || uniform)
                {
                    const double clipped_top = fmax(top, horizon_max);
                    if (clipped_top < bottom)
                    {
                        paint_ground_rect(ImVec2(left, clipped_top), ImVec2(right, bottom), color);
                    }
                    return;
                }
                const int mid_x = (left + right) / 2;
                const int mid_y = (top + bottom) / 2;
                if (right - left > 1 && bottom - top > 1)
                {
                    self(self, left, top, mid_x, mid_y);
                    self(self, mid_x, top, right, mid_y);
                    self(self, left, mid_y, mid_x, bottom);
                    self(self, mid_x, mid_y, right, bottom);
                }
                else if (right - left > 1)
                {
                    self(self, left, top, mid_x, bottom);
                    self(self, mid_x, top, right, bottom);
                }
                else
                {
                    self(self, left, top, right, mid_y);
                    self(self, left, mid_y, right, bottom);
                }
            };
            if (start_preview || continue_preview)
            {
                if (start_preview)
                {
                    ground_cache_valid = false;
                    paced_preview = panning_preview || refresh_preview
                        || (moving_preview && (motion_sampling || (paced_preview && !preview_tiles.empty())));
                    preview_tiles.clear();
                    refined_tiles = 0;
                    saved_cpu_rectangles.clear();
                    saved_gpu_rectangles.clear();
                    painted_channels = {};
                    preview_light = ground_light;
                    preview_key = ground_key;
                    // Resume refinement with full stationary color samples.
                    auto& preview_inputs = std::get<2>(preview_key);
                    preview_inputs[preview_inputs.size() - 2] = 1;
                    preview_inputs.back() = 1;
                    preview_latitude = viewer_lat;
                    preview_longitude = viewer_lon;
                    constexpr int sample_step = 8;
                    const auto color_at = [&](int x, int y)
                    {
                        const double sample_y = std::clamp(std::max(double(y), min_hz_y_at_x[std::min(x, screen_w - 1)] + .5),
                            .5, ground_height - .5);
                        const auto coord = ground_coord(x, sample_y);
                        return shade_ground(surface_sample(coord.first, coord.second));
                    };
                    for (int x = 0; x < screen_w; x += 32)
                    {
                        const int right = std::min(screen_w, x + 32);
                        const double first = *std::min_element(min_hz_y_at_x.begin() + x, min_hz_y_at_x.begin() + right);
                        for (int y = 0; y < ground_height; y += 32)
                        {
                            const int bottom = std::min(ground_height, y + 32);
                            if (bottom <= first) continue;
                            auto& tile = preview_tiles.emplace_back(GroundPreviewTile{x, y, right, bottom, {}});
                            if (surface_water)
                            {
                                for (int row = y; row < bottom; row += sample_step)
                                    for (int column = x; column < right; column += sample_step)
                                        paint_wet_tile(tile.colors, column, row,
                                            std::min(right, column + sample_step), std::min(bottom, row + sample_step));
                                continue;
                            }
                            const int rows = (bottom - y + sample_step - 1) / sample_step;
                            const int columns = (right - x + sample_step - 1) / sample_step;
                            std::array<std::array<ImU32, 5>, 5> colors;
                            for (int row = 0; row <= rows; ++row)
                                for (int column = 0; column <= columns; ++column)
                                    colors[row][column] = color_at(std::min(right, x + column * sample_step),
                                        std::min(bottom, y + row * sample_step));
                            for (int row = 0; row < rows; ++row)
                                for (int column = 0; column < columns; ++column)
                                    tile.colors.push_back({x + column * sample_step, y + row * sample_step,
                                        std::min(right, x + (column + 1) * sample_step),
                                        std::min(bottom, y + (row + 1) * sample_step), colors[row][column],
                                        {colors[row][column + 1], colors[row + 1][column + 1], colors[row + 1][column]}});
                        }
                    }
                }
                else
                {
                    for (const auto& rectangle : saved_cpu_rectangles)
                        ground->AddRectFilled(rectangle.low, rectangle.high, rectangle.color);
                    const auto batch = static_cast<size_t>(std::ceil(preview_tiles.size() * 15.0 * refinement_rate / 100.0));
                    const size_t end = std::min(preview_tiles.size(), refined_tiles + batch);
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8 * refinement_rate);
                    for (; refined_tiles < end; ++refined_tiles)
                    {
                        const auto& tile = preview_tiles[refined_tiles];
                        patch(patch, tile.left, tile.top, tile.right, tile.bottom);
                        if (paced_preview && std::chrono::steady_clock::now() >= deadline)
                        {
                            ++refined_tiles;
                            break;
                        }
                    }
                    saved_gpu_rectangles.insert(saved_gpu_rectangles.end(), gpu_rectangles.begin(), gpu_rectangles.end());
                    gpu_rectangles = saved_gpu_rectangles;
                    if (refined_tiles == preview_tiles.size())
                    {
                        ground_cache_valid = retain_ground
                            && saved_cpu_rectangles.size() < 1048576 && saved_gpu_rectangles.size() <= 1048576;
                        saved_ground_key = ground_key;
                        painted_latitude = viewer_lat;
                        painted_longitude = viewer_lon;
                        painted_light = preview_light;
                    }
                }
                for (size_t tile = refined_tiles; tile < preview_tiles.size(); ++tile)
                    gpu_rectangles.insert(gpu_rectangles.end(), preview_tiles[tile].colors.begin(), preview_tiles[tile].colors.end());
                if (refined_tiles == preview_tiles.size()) preview_tiles.clear();
                precipitation_stats.ground_cache_reason = panning_preview ? "panning preview"
                    : cold_preview ? "initial preview" : moving_preview ? "walking preview" : "refining";
                precipitation_stats.ground_cache_hit = false;
            }
            else if (reuse_ground)
            {
                for (const auto& rectangle : saved_cpu_rectangles)
                    ground->AddRectFilled(rectangle.low, rectangle.high, rectangle.color);
                if (uniform_lit_source) paint_uniform_source();
                else gpu_rectangles = saved_gpu_rectangles;
            }
            else
            {
                saved_cpu_rectangles.clear();
                painted_channels = {};
                if (uniform_lit_source)
                {
                    remember_channels(uniform_source);
                    paint_uniform_source();
                }
                else if (gpu_ground && !paint_biomes)
                {
                    // Dry worlds retain their local ground color, without sampling distant
                    // atlas pixels. One GPU rectangle supplies continuous distance veiling.
                    gpu_rectangles.push_back({0, 0, screen_w, ground_height, unveiled_terraincol});
                }
                else
                {
                    for (int x = 0; x < screen_w; x += 32)
                    {
                        for (int y = 0; y < dispcy * 2.0; y += 32)
                        {
                            patch(patch, x, y, std::min(screen_w, x + 32), std::min((int)(dispcy * 2.0), y + 32));
                        }
                    }
                }
                ground_cache_valid = retain_ground && map && map->is_complete() && !generating_fic_texture
                    && gpu_rectangles.size() <= 1048576;
                if (ground_cache_valid)
                {
                    saved_ground_key = std::move(ground_key);
                    painted_latitude = viewer_lat;
                    painted_longitude = viewer_lon;
                    painted_light = ground_light;
                    saved_gpu_rectangles = gpu_rectangles;
                }
            }
            if (gpu_ground) queue_horizon_ground_gpu(std::move(gpu_rectangles));
            precipitation_stats.ground_paint_milliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - ground_paint_start).count();
            if (!reuse_ground && !start_preview && !continue_preview && ground_stride == 1)
                full_ground_paint_ms = precipitation_stats.ground_paint_milliseconds;
        }

        if (mapped_skyline)
        {
            const auto relief_started = std::chrono::steady_clock::now();
            ImDrawList* ground = ImGui::GetBackgroundDrawList();
            const double focal = surface_focal();
            const double sine = surface_sin_altitude(), cosine = surface_cos_altitude();
            const int motion_stride = horizon_mapped_terrain_always_per_pixel ? 1 : 4 * horizon_quality.ground_stride();
            const bool interpolate_relief = airless_moon || (p && p->get_surface_pressure() > 0);
            double dry_slope = -INFINITY;
            double wet_slope = -INFINITY;
            if (surface.has_measured_shore() && interpolate_relief && horizon_fast_path(206)
                && !horizon_terrain_cpu_reference && eye_over_basin > 0 && surface_curvature() > 0
                && surface.basin_at(viewer_lat, viewer_lon))
            {
                for (double reach = 2048; reach >= 2; reach *= .5)
                {
                    SurfaceSampler::Sample material;
                    const double cap = reach / surface_radius + 1e-10;
                    const bool basin = horizon_fast_path(209) && surface.shore_basin_within_cap(viewer_lat, viewer_lon, cap);
                    if (!basin && (!surface.uniform_sample(viewer_lat, viewer_lon, cap, material)
                        || (!material.water && material.material != SurfaceMaterial::ice))) continue;
                    // Bound both the first profile hit and the nearer intersection with sea level.
                    wet_slope = std::min(mapped_skyline->minimum_profile_slope(reach),
                        -eye_over_basin / reach - surface_curvature() * reach);
                    break;
                }
            }
            if (surface_water && interpolate_relief && horizon_fast_path(203) && !horizon_terrain_cpu_reference
                && !surface.basin_at(viewer_lat, viewer_lon))
            {
                // Measured relief can certify dry ground across a color atlas boundary.
                // Otherwise all displaced samples must stay in one dry atlas pixel.
                const double displacement_angle = surface_biomes ? biome_angle : 0;
                for (double reach = 2048; reach >= 2; reach *= .5)
                {
                    RGB3 color;
                    const double angle = reach / surface_radius + 1e-10;
                    const bool dry = surface.has_measured_shore()
                        ? surface.shore_dry_within_cap(viewer_lat, viewer_lon, angle)
                        : map->color_within_cap(viewer_lat, viewer_lon, angle + displacement_angle, color, false);
                    if (dry)
                    {
                        dry_slope = mapped_skyline->minimum_profile_slope(reach);
                        break;
                    }
                }
            }
            const double certified_slope = std::max(dry_slope, wet_slope);
            const auto view_key = std::make_tuple(cel, map, local_surface_revision, whereami, viewer_lat, viewer_lon,
                surface_eye, surface_radius, surface_curvature(), azimuth, altitude, zoom, dispcx, dispcy,
                screen_w, ground_height, shore_displacement, redlight_mode, interpolate_relief, material_key);
            const auto lighting_key = std::make_tuple(
                std::round(terrain_light.x * 1000), std::round(terrain_light.y * 1000), std::round(terrain_light.z * 1000),
                direct_flux, ambient_flux, solar_sine, instellation_scale, terrain_tint,
                ground_light, haze.extinction, haze.light, haze.sky_opacity);
            struct ReliefTile { ImVec2 low, high; ImU32 color; std::array<ImU32, 3> corners{}; };
            constexpr unsigned int water_group = 1, land_group = 2;
            const bool reuse_basin_material = horizon_fast_path(205) && !horizon_terrain_cpu_reference;
            const auto blend_group = [](const SurfaceSampler::Sample& sample) -> unsigned int
            {
                return sample.water ? water_group : sample.material == SurfaceMaterial::ice ? 0 : land_group;
            };
            struct ReliefSample { double distance; ImU32 color; unsigned int group = 0; };
            struct ReliefPaint
            {
                std::vector<ReliefTile> tiles;
                std::vector<double> columns;
                std::vector<ReliefSample> upper_samples, lower_samples;
                int stride = 0, next_row = 0;
                std::decay_t<decltype(lighting_key)> shading_key;
                TerrainLighting lighting;
            };
            static std::optional<std::decay_t<decltype(view_key)>> previous_view;
            static int previous_frame = -1;
            static std::chrono::steady_clock::time_point last_motion;
            static ReliefPaint visible, pending;
            const int frame = ImGui::GetFrameCount();
            const bool view_changed = previous_view != view_key || (frame != previous_frame && frame != previous_frame + 1);
            previous_view = view_key;
            previous_frame = frame;
            const auto now = std::chrono::steady_clock::now();
            if (view_changed || dragging) last_motion = now;
            const bool settling = now - last_motion < std::chrono::milliseconds(10);
            const auto begin_paint = [&](ReliefPaint& paint, int stride)
            {
                paint.tiles.clear();
                paint.columns.assign(screen_w, ground_height);
                paint.upper_samples.clear();
                paint.stride = stride;
                paint.next_row = 0;
                paint.shading_key = lighting_key;
                paint.lighting = current_lighting;
            };
            const auto paint_rows = [&](ReliefPaint& paint, std::chrono::steady_clock::time_point deadline)
            {
                const int tile = paint.stride;
                const bool interpolate_tiles = interpolate_relief && tile > 1;
                const auto sightline = [&](double x, double y)
                {
                    const double east = (x - dispcx) / focal;
                    const double vertical = (dispcy - y) / focal;
                    const double north = cosine - vertical * sine;
                    const double up = vertical * cosine + sine;
                    return std::make_pair(azimuth + atan2(east, north), up / fmax(1e-12, hypot(east, north)));
                };
                const auto shade_hit = [&](const std::pair<double, double>& ray, double distance, bool classify_material,
                    const MappedSurfacePoint* point = nullptr) -> ReliefSample
                {
                    if (!std::isfinite(distance)) return {distance, 0};
                    const auto [lat, lon] = point && point->basin ? point->coordinates : surface_coord(distance, ray.first);
                    if (point && point->basin && (classify_material || !airless_moon))
                    {
                        const auto& material = point->material;
                        const unsigned int group = !classify_material ? 0 : surface.water_sample(material) ? water_group
                            : material.second == SurfaceMaterial::ice ? 0 : land_group;
                        return {distance, pressure_haze_color(paint.lighting.haze,
                            surface_color_with_light(material.first, sampled_illumination(paint.lighting, lat, lon, point->basin)),
                            distance), group};
                    }
                    const auto sample = classify_material ? surface.sample(lat, lon)
                        : SurfaceSampler::Sample{surface_sample(lat, lon)};
                    return {distance, pressure_haze_color(paint.lighting.haze,
                        surface_color_with_light(sample.color, sampled_illumination(paint.lighting, lat, lon)), distance),
                        classify_material ? blend_group(sample) : 0};
                };
                const auto sample_at = [&](const std::pair<double, double>& ray, bool classify_water = false)
                {
                    MappedSurfacePoint point;
                    const double distance = mapped_distance(ray.first, ray.second, reuse_basin_material ? &point : nullptr);
                    return shade_hit(ray, distance, classify_water, &point);
                };
                const auto hits_terrain = [&](double x, double y)
                {
                    const auto [bearing, slope] = sightline(x, y);
                    return surface_water ? std::isfinite(mapped_distance(bearing, slope))
                        : mapped_skyline->covers_slope(bearing, slope);
                };
                // Shade each surface tile at the first terrain hit. Resolve mixed sky
                // and ground tiles at pixel centers to preserve the skyline.
                const auto sample_row = [&](std::vector<ReliefSample>& samples, int y)
                {
                    const int columns = (screen_w + tile - 1) / tile;
                    samples.resize(columns + 1);
                    for (int i = 0; i <= columns; ++i)
                        samples[i] = sample_at(sightline(std::min(screen_w, i * tile), y), surface_water);
                };
                if (interpolate_tiles && paint.upper_samples.empty()) sample_row(paint.upper_samples, paint.next_row);
                while (paint.next_row < ground_height)
                {
                    const int y = paint.next_row;
                    const int bottom = std::min(ground_height, y + tile);
                    if (interpolate_tiles) sample_row(paint.lower_samples, bottom);
                    int start = 0;
                    ImU32 previous = 0;
                    const auto run = [&](int x, ImU32 color)
                    {
                        if (color == previous) return;
                        if (previous) paint.tiles.push_back({ImVec2(start, y), ImVec2(x, bottom), previous});
                        start = x;
                        previous = color;
                    };
                    for (int x = 0; x < screen_w; x += tile)
                    {
                        const int right = std::min(screen_w, x + tile);
                        const auto ray = sightline((x + right) * .5, (y + bottom) * .5);
                        MappedSurfacePoint center_point;
                        const double basin_depth = surface_water ? mapped_distance(ray.first, ray.second,
                            reuse_basin_material ? &center_point : nullptr) : double(INFINITY);
                        const bool hit = surface_water ? std::isfinite(basin_depth)
                            : mapped_skyline->covers_slope(ray.first, ray.second);
                        bool uniform_tile = false;
                        if (interpolate_tiles && hit && std::isfinite(certified_slope))
                        {
                            const double top_vertical = (dispcy - y) / focal;
                            const double bottom_vertical = (dispcy - bottom) / focal;
                            const double up = std::max(top_vertical * cosine + sine, bottom_vertical * cosine + sine);
                            const double north = std::max(fabs(cosine - top_vertical * sine), fabs(cosine - bottom_vertical * sine));
                            const double east = std::max(fabs(x - dispcx), fabs(right - dispcx)) / focal;
                            // Negative slopes are highest with the largest horizontal denominator.
                            uniform_tile = up < 0 && up / fmax(1e-12, hypot(east, north)) + 1e-12 < certified_slope;
                        }
                        bool mixed = tile > 1 && !uniform_tile && (hits_terrain(x + .5, y + .5) != hit || hits_terrain(right - .5, y + .5) != hit
                            || hits_terrain(x + .5, bottom - .5) != hit || hits_terrain(right - .5, bottom - .5) != hit);
                        if (interpolate_tiles && hit && !mixed)
                        {
                            const int column = x / tile;
                            const auto tl = paint.upper_samples[column], tr = paint.upper_samples[column + 1];
                            const auto bl = paint.lower_samples[column], br = paint.lower_samples[column + 1];
                            const double near_distance = std::min({tl.distance, tr.distance, bl.distance, br.distance});
                            const double far_distance = std::max({tl.distance, tr.distance, bl.distance, br.distance});
                            // Resolve silhouettes and sudden depth changes at pixel centers.
                            mixed = !std::isfinite(far_distance) || far_distance > 2 * near_distance;
                            if (!mixed && surface_water && !uniform_tile)
                            {
                                // Ice can blend with either side of the coastline. A tile
                                // containing both open water and land must use exact samples.
                                unsigned int groups = tl.group | tr.group | bl.group | br.group;
                                mixed = groups == (water_group | land_group);
                                // A narrow coast can cross a tile without touching its corners.
                                for (int row = y; row < bottom && !mixed; ++row)
                                {
                                    for (int col = x; col < right; ++col)
                                    {
                                        const auto pixel_ray = sightline(col + .5, row + .5);
                                        MappedSurfacePoint point;
                                        const double distance = mapped_distance(pixel_ray.first, pixel_ray.second,
                                            reuse_basin_material ? &point : nullptr);
                                        if (!std::isfinite(distance))
                                        {
                                            mixed = true;
                                            break;
                                        }
                                        if (reuse_basin_material)
                                        {
                                            if (!point.basin)
                                            {
                                                const auto [lat, lon] = surface_coord(distance, pixel_ray.first);
                                                point.material = surface.info(lat, lon);
                                            }
                                            groups |= surface.water_sample(point.material) ? water_group
                                                : point.material.second == SurfaceMaterial::ice ? 0 : land_group;
                                        }
                                        else
                                        {
                                            const auto [lat, lon] = surface_coord(distance, pixel_ray.first);
                                            groups |= blend_group(surface.sample(lat, lon));
                                        }
                                        if (groups == (water_group | land_group))
                                        {
                                            mixed = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (!mixed)
                            {
                                if (tl.color == tr.color && tl.color == bl.color && tl.color == br.color)
                                    run(x, tl.color);
                                else
                                {
                                    run(x, 0);
                                    paint.tiles.push_back({ImVec2(x, y), ImVec2(right, bottom), tl.color,
                                        {tr.color, br.color, bl.color}});
                                }
                                for (int i = x; i < right; ++i) paint.columns[i] = std::min(paint.columns[i], double(y));
                                continue;
                            }
                        }
                        if (!mixed)
                        {
                            const ImU32 color = surface_water ? shade_hit(ray, basin_depth, false, &center_point).color
                                : hit ? sample_at(ray).color : 0;
                            run(x, color);
                            if (hit) for (int column = x; column < right; ++column)
                                paint.columns[column] = std::min(paint.columns[column], double(y));
                            continue;
                        }
                        run(x, 0);
                        for (int column = x; column < right; ++column)
                            for (int row = y; row < bottom; ++row)
                            {
                                const ImU32 color = sample_at(sightline(column + .5, row + .5)).color;
                                if (!color) continue;
                                paint.tiles.push_back({ImVec2(column, row), ImVec2(column + 1, row + 1), color});
                                paint.columns[column] = std::min(paint.columns[column], double(row));
                            }
                    }
                    run(screen_w, 0);
                    if (interpolate_tiles) paint.upper_samples.swap(paint.lower_samples);
                    paint.next_row = bottom;
                    if (std::chrono::steady_clock::now() >= deadline) break;
                }
            };
            if (settling || fabs(simnow - shading_now) > 300)
            {
                pending.stride = 0;
                if (view_changed
                    || visible.stride != motion_stride
                    || visible.shading_key != lighting_key
                    || fabs(simnow - shading_now) > 300
                   )
                {
                    begin_paint(visible, motion_stride);
                    paint_rows(visible, std::chrono::steady_clock::time_point::max());
                    shading_now = simnow;
                }
            }
            else
            {
                // Keep displaying the completed pass until the next one covers the entire view.
                // A moving camera discards the partial pass and immediately repaints at the motion stride.
                if (pending.stride == 0)
                {
                    const int target_stride = std::max(1, visible.stride / 2);
                    if (target_stride < visible.stride || visible.shading_key != lighting_key)
                        begin_paint(pending, target_stride);
                }
                if (pending.stride != 0)
                {
                    const bool refining = pending.stride < visible.stride;
                    const auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds(refining ? 12 * refinement_rate : 2);
                    paint_rows(pending, deadline);
                    if (pending.next_row == ground_height)
                    {
                        std::swap(visible, pending);
                        pending.stride = 0;
                    }
                }
            }
            precipitation_stats.ground_sample_stride = visible.stride;
            min_hz_y_at_x = visible.columns;
            for (const auto& tile : visible.tiles)
            {
                if (tile.corners[0])
                    ground->AddRectFilledMultiColor(tile.low, tile.high, tile.color, tile.corners[0], tile.corners[1], tile.corners[2]);
                else ground->AddRectFilled(tile.low, tile.high, tile.color);
            }
            if (!min_hz_y_at_x.empty()) min_hz_y = *std::min_element(min_hz_y_at_x.begin(), min_hz_y_at_x.end());
            precipitation_stats.ground_paint_milliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - relief_started).count();
        }
        #if horizon_distant_terrain_lighting
        if (lit_distant_skyline && !mapped_skyline && !full_ground_view)
        {
            const Point light_point = light_source
                ? rotate3D(to_viewer_plane(light_source->tmprel), center, yaxis, -azimuth_correction) : Point(0, 1, 0);
            const double light_length = fmax(1e-12, light_point.magnitude());
            const std::array<double, 3> light = {light_point.x / light_length, light_point.y / light_length, light_point.z / light_length};
            ImDrawList* terrain_draw = ImGui::GetBackgroundDrawList();
            const ImDrawListFlags saved_flags = terrain_draw->Flags;
            terrain_draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
            const auto project_layer = [&](double bearing, double elevation, ImVec2& projected)
            {
                Point direction(sin(bearing) * cos(elevation), sin(elevation), cos(bearing) * cos(elevation));
                direction = rotate3D(direction, center, yaxis, -azimuth);
                direction = rotate3D(direction, center, xaxis, altitude);
                if (direction.z <= 1e-5) return false;
                projected = ImVec2(dispcx + surface_focal() * direction.x / direction.z,
                    dispcy - surface_focal() * direction.y / direction.z);
                return std::isfinite(projected.x) && std::isfinite(projected.y);
            };
            const auto& layers = lit_distant_skyline->layers();
            // The cache clips every band against nearer terrain before these back-to-front draws.
            for (auto layer = layers.rbegin(); layer != layers.rend(); ++layer)
            {
                ImVec2 polygon[4];
                if (!project_layer(layer->bearing_left, layer->top_left, polygon[0])
                    || !project_layer(layer->bearing_right, layer->top_right, polygon[1])
                    || !project_layer(layer->bearing_right, layer->bottom_right, polygon[2])
                    || !project_layer(layer->bearing_left, layer->bottom_left, polygon[3])) continue;
                const double left = fmin(polygon[0].x, polygon[3].x), right = fmax(polygon[1].x, polygon[2].x);
                const double top = fmin(polygon[0].y, polygon[1].y), bottom = fmax(polygon[2].y, polygon[3].y);
                if (right < 0 || left > dispcx * 2 || bottom < 0 || top > dispcy * 2) continue;
                const double center_x = .25 * (polygon[0].x + polygon[1].x + polygon[2].x + polygon[3].x);
                const double center_y = .25 * (polygon[0].y + polygon[1].y + polygon[2].y + polygon[3].y);
                if (terrain_mesh && terrain_raster.distance_at(center_x, center_y) < layer->distance) continue;
                const auto [lat, lon] = surface_coord(layer->distance, .5 * (layer->bearing_left + layer->bearing_right));
                if (surface_water && surface.basin_at(lat, lon)) continue;
                const double incidence = layer->normal[0] * light[0] + layer->normal[1] * light[1] + layer->normal[2] * light[2];
                const RGB3 layer_rgb = surface_water ? surface_sample(lat, lon) : distant_ground_rgb;
                const ImU32 color = pressure_haze_color(haze,
                    surface_color_with_light(layer_rgb, terrain_illumination(current_lighting, lat, lon, incidence)), layer->distance);
                terrain_draw->AddQuadFilled(polygon[0], polygon[1], polygon[2], polygon[3], color);
            }
            terrain_draw->Flags = saved_flags;
        }
        #endif

        const bool draw_water_waves = (draw_mapped_ground || mapped_skyline) && surface_water && screen_w > 0;
        bool certified_dry = false;
        if (horizon_fast_path(6) && draw_water_waves && surface_radius > 0)
        {
            const double reach = terrain_mesh ? std::max(surface_range,
                std::min(std::max(60000.0, surface_range * 8.0), surface_radius * .15)) : surface_range;
            SurfaceSampler::Sample footprint;
            certified_dry = surface.uniform_sample(viewer_lat, viewer_lon, reach / surface_radius + 1e-8,
                footprint) && !footprint.water;
        }
        if (draw_water_waves && !certified_dry)
        {
            double wave_t = ImGui::GetTime();
            static std::vector<GlintSource> retained_glint_sources;
            std::vector<GlintSource> uncached_glint_sources;
            auto& glint_sources = performance_enabled(50) ? retained_glint_sources : uncached_glint_sources;
            glint_sources.clear();
            CelestialObject *sun_obj = mycenobj ? mycenobj : (whereami >= 0 ? cels[whereami]->get_light_center() : nullptr);
            if (sun_obj)
            {
                double sun_elev = sun_obj->Decl_as_radians(here);
                if (sun_elev > 0.0)
                {
                    Point sun_pt = to_viewer_plane(sun_obj->tmprel);
                    Cartesian2D sun_cart(sun_pt, azimuth + azimuth_correction, altitude, zoom);
                    if (sun_cart.x > -1.5 && sun_cart.x < 1.5)
                    {
                        double low_factor = 0.0;
                        if (sun_elev < WAVE_GLINT_LOW_SUN_ELEV)
                        {
                            low_factor = (WAVE_GLINT_LOW_SUN_ELEV - sun_elev) / WAVE_GLINT_LOW_SUN_ELEV * 2.0;
                        }
                        double warm_r = 180.0 + 50.0 * low_factor;
                        double warm_g = 160.0 - 10.0 * low_factor;
                        double warm_b = 120.0 - 50.0 * low_factor;
                        glint_sources.push_back({
                            sun_cart.x * dispcx + dispcx,
                            sun_elev,
                            low_factor,
                            1.0,
                            warm_r,
                            warm_g,
                            warm_b
                        });
                    }
                }
            }

            for (int ci : frame_bright_candidates())
            {
                if (cels[ci]->deleted || ci == whereami || cels[ci] == sun_obj)
                {
                    continue;
                }

                double vmag = vmag_cache[ci];
                if (vmag > -1.5)
                {
                    continue;
                }

                double elev = cels[ci]->Decl_as_radians(here);
                if (elev <= 0.0)
                {
                    continue;
                }

                Point obj_pt = to_viewer_plane(cels[ci]->tmprel);
                Cartesian2D obj_cart(obj_pt, azimuth + azimuth_correction, altitude, zoom);
                if (obj_cart.x <= -1.5 || obj_cart.x >= 1.5)
                {
                    continue;
                }

                double mag_term = (-vmag - 1.5) / 13.0;
                double intensity = fmin(1.0, sqrt(fmax(0.0, mag_term)));
                if (is_day > 0.0 && vmag > -18.0)
                {
                    intensity *= fmax(0.0, 1.0 - is_day * 1.5);
                }
                if (intensity < 0.01)
                {
                    continue;
                }

                double low_factor = 0.0;
                if (elev < WAVE_GLINT_LOW_SUN_ELEV)
                {
                    low_factor = (WAVE_GLINT_LOW_SUN_ELEV - elev) / WAVE_GLINT_LOW_SUN_ELEV * 2.0;
                }

                const Color objcol = water_light_color(cels[ci]);
                double br = objcol.red;
                double bg = objcol.green;
                double bb = objcol.blue;

                double warm_r = fmin(255.0, br * 180.0 + 50.0 * low_factor);
                double warm_g = fmax(0.0, bg * 160.0 - 10.0 * low_factor);
                double warm_b = fmax(0.0, bb * 120.0 - 50.0 * low_factor);

                glint_sources.push_back({
                    obj_cart.x * dispcx + dispcx,
                    elev,
                    low_factor,
                    intensity,
                    warm_r,
                    warm_g,
                    warm_b
                });
            }

            if (glint_sources.size() > 1)
            {
                std::stable_sort(glint_sources.begin(), glint_sources.end(), [](const GlintSource &a, const GlintSource &b)
                {
                    return a.intensity > b.intensity;
                });
                if (glint_sources.size() > 16)
                {
                    glint_sources.resize(16);
                }
            }

            double max_low_factor = 0.0;
            for (const auto &gsrc : glint_sources)
            {
                if (gsrc.low_factor * gsrc.intensity > max_low_factor)
                {
                    max_low_factor = gsrc.low_factor * gsrc.intensity;
                }
            }

            double R_planet = shared_surface ? surface_radius : cel->get_equatorial_radius();
            if (R_planet <= 0)
            {
                R_planet = cel->volumetric_mean_radius;
            }
            if (R_planet <= 0)
            {
                R_planet = earth_radius;
            }

            double horizon_lift_rad = 0;
            if ((cel->typeclass() == class_planet || cel->typeclass() == class_moon) && !uses_gaseous_map(cel->type))
            {
                p = (Planet*)cel;
                horizon_lift_rad = shared_surface ? surface_lift : p->atmospheric_horizon_lift();
            }

            double h_eye = shared_surface ? surface_eye : fmax(0.01, viewer_eye_height);
            double horizon_dip_rad = (R_planet > 0) ? acos(R_planet / (R_planet + h_eye)) : 0.0;
            double net_horizon_angle = horizon_lift_rad - horizon_dip_rad;
            double delta_horizon = -net_horizon_angle;
            double delta_near = atan(h_eye / WAVE_NEAR_DIST);

            double delta_far = delta_horizon;
            if (delta_far >= delta_near)
            {
                delta_far = delta_near - 0.001;
            }

            struct WavePoint
            {
                double wx = 0, wy = 0, u_world = 0, v_world = 0, amplitude = 0;
                int column = 0;
                bool visible = false;
            };
            struct WaveSpan
            {
                size_t first, last;
                bool uniform = false;
                SurfaceSampler::Sample value;
            };
            struct WaveRow
            {
                double distance = 0;
                std::vector<WavePoint> points;
                std::vector<WaveSpan> spans;
            };
            static std::vector<WaveRow> wave_rows;
            // Keep wave detail in step with the mapped ground while it refines.
            double wave_scale = horizon_quality.wave_scale();
            if (mapped_skyline && horizon_quality.should_undo_terrain_refinement())
                wave_scale = std::min(wave_scale, .75);
            if (water_cpu_reference || (mapped_skyline && precipitation_stats.ground_sample_stride == 1))
                wave_scale = 1.0;
            const int num_wave_rows = std::max(2, static_cast<int>(std::lround(WAVE_NUM_ROWS * wave_scale)));
            const int num_steps = std::max(1, static_cast<int>(std::lround(WAVE_STEPS_PER_ROW * wave_scale)));
            auto wave_key = std::make_tuple(whereami, R_planet, surface_radius, surface_eye, surface_lift,
                surface_range, delta_far, delta_near, azimuth, altitude, zoom, dispcx, dispcy, screen_w,
                num_wave_rows, num_steps);
            static decltype(wave_key) saved_wave_key;
            static bool wave_valid = false;
            const bool geometry_changed = !wave_valid || wave_key != saved_wave_key;
            const bool rebuild_geometry = water_cpu_reference || !performance_enabled(51) || geometry_changed;
            if (rebuild_geometry)
            {
                ++water_stats.geometry_builds;
                wave_rows.resize(num_wave_rows);
                for (int wr_i = 1; wr_i <= num_wave_rows; ++wr_i)
                {
                    WaveRow& row = wave_rows[wr_i - 1];
                    double u = (num_wave_rows > 1)
                        ? (wr_i - 1.0 + WAVE_PERSPECTIVE_OFFSET) / (num_wave_rows - 1.0 + WAVE_PERSPECTIVE_OFFSET)
                        : 1.0;
                    double blend = pow(1.0 - u, WAVE_PERSPECTIVE_EXP);
                    double delta = delta_far + (delta_near - delta_far) * blend;
                    const double slope = tan(delta);
                    const double curvature = surface_curvature();
                    const double root = sqrt(fmax(0.0, slope * slope - 4.0 * curvature * surface_eye));
                    row.distance = slope + root > 0
                        ? fmin(surface_range, 2.0 * surface_eye / (slope + root)) : surface_range;
                    const double step_angle = (0.9 / fmax(0.3, zoom)) / (double)num_steps;
                    const double row_offset = (wr_i % 2 == 1) ? (0.5 * step_angle) : 0.0;
                    const Point row_point = horizon_fast_path(6) ? rotate3D(zaxis, center, xaxis, delta) : center;
                    const double row_amplitude = horizon_fast_path(6) ? fmax(0.5, fmin(4.5,
                        (0.04 / fmax(1.0, row.distance * 0.1)) * dispcx * zoom)) : 0;
                    row.points.resize(num_steps * 2 + 1);
                    for (int si = -num_steps; si <= num_steps; ++si)
                    {
                        WavePoint& sample = row.points[si + num_steps];
                        const double th_rel = si * step_angle + row_offset;
                        const double th_world = azimuth + th_rel;
                        Point pt_w = horizon_fast_path(6) ? row_point : rotate3D(zaxis, center, xaxis, delta);
                        pt_w = rotate3D(pt_w, center, yaxis, th_world);
                        Cartesian2D cart(pt_w, azimuth, altitude, zoom);
                        sample.wx = cart.x * dispcx + dispcx;
                        sample.wy = cart.y * dispcx + dispcy;
                        sample.visible = cart.x >= -1e10 && sample.wx >= -20 && sample.wx <= dispcx * 2 + 20
                            && sample.wy >= -20 && sample.wy <= dispcy * 2 + 20;
                        sample.column = sample.visible
                            ? static_cast<int>(std::clamp(round(sample.wx), 0.0, double(screen_w - 1))) : 0;
                        sample.u_world = row.distance * sin(th_world);
                        sample.v_world = row.distance * cos(th_world);
                        sample.amplitude = horizon_fast_path(6) ? row_amplitude : fmax(0.5, fmin(4.5,
                            (0.04 / fmax(1.0, row.distance * 0.1)) * dispcx * zoom));
                    }
                }
                saved_wave_key = wave_key;
                wave_valid = true;
            }

            auto bounds_key = std::make_tuple(map, local_surface_revision,
                map && map->is_complete(), generating_fic_texture, water_favorable, surface_biomes,
                p && surface.surface_life_allowed(), ocean_world, p ? p->has_water : 0.0f, cel->type, terrain_mesh, shore_displacement,
                surface.has_measured_shore(),
                p ? p->vegetation_r : 0, p ? p->vegetation_g : 0, p ? p->vegetation_b : 0, water_cpu_reference, bool(PERF_P052_WAVES && performance_enabled(52)));
            static decltype(bounds_key) saved_bounds_key;
            static double bounds_latitude = NAN, bounds_longitude = NAN, bounds_padding = 0;
            static std::vector<double> saved_wave_horizon;
            static bool wave_bounds_active = false;
            static unsigned int saved_clipped = 0, saved_land = 0;
            const double walking_padding = walking_input && horizon_motion_ground_sampling
                && std::isfinite(horizon_ground_motion_budget_ms) ? 4.0 / surface_radius : 0;
            // The local wave frame can rotate about both geographic axes.
            const double bounds_travel = fabs(viewer_lat - bounds_latitude)
                + fabs(std::remainder(viewer_lon - bounds_longitude, 2 * _pi));
            const bool rebuild_bounds = geometry_changed || water_cpu_reference || bounds_key != saved_bounds_key
                || bounds_padding != walking_padding || !(bounds_travel <= bounds_padding)
                || saved_wave_horizon.size() != static_cast<size_t>(screen_w)
                || !std::equal(saved_wave_horizon.begin(), saved_wave_horizon.end(), min_hz_y_at_x.begin());
            if (rebuild_bounds)
            {
                ++water_stats.bounds_builds;
                saved_clipped = saved_land = 0;
                // Surface coordinates use the base intersection or the mesh's radial distance.
                // Double its farthest row to cover the CPU raster tolerance; larger domains retain all spans.
                const double farthest = terrain_mesh
                    ? fmin(fmax(60000.0, surface_range * 8.0), surface_radius * .15) : surface_range;
                const double maximum_distance = 2 * std::max(surface_range, farthest);
                SurfaceSampler::Sample footprint;
                wave_bounds_active = PERF_P052_WAVES && performance_enabled(52)
                    && (PERF_P052_BOUNDARY || surface.uniform_sample(viewer_lat, viewer_lon,
                        maximum_distance / surface_radius + walking_padding + 1e-10, footprint));
                const bool certify_land = wave_bounds_active && !water_cpu_reference && maximum_distance <= 1e6
                    && maximum_distance <= _pi * surface_radius;
                for (auto& row : wave_rows)
                {
                    row.spans.clear();
                    if (!wave_bounds_active)
                    {
                        row.spans.push_back({0, row.points.size(), false, {}});
                        continue;
                    }
                    size_t first = 0;
                    while (first < row.points.size())
                    {
                        const auto eligible = [&](size_t i)
                        {
                            const auto& point = row.points[i];
                            return point.visible && point.wy >= min_hz_y_at_x[point.column] - 2.0;
                        };
                        if (!eligible(first))
                        {
                            ++saved_clipped;
                            ++first;
                            continue;
                        }
                        size_t last = first + 1;
                        while (last < row.points.size() && last - first < 16 && eligible(last)) ++last;
                        bool land = false, uniform = false;
                        SurfaceSampler::Sample value;
                        if (certify_land)
                        {
                            double left = 1e100, right = -1e100, top = 1e100, bottom = -1e100;
                            for (size_t i = first; i < last; ++i)
                            {
                                const auto& point = row.points[i];
                                const double point_bottom = std::max(point.wy + point.amplitude, min_hz_y_at_x[point.column]);
                                const double point_top = std::min(point.wy - point.amplitude, min_hz_y_at_x[point.column]);
                                // Connecting endpoints are stored as floats by ImGui.
                                const double guard = 2.0 + 16 * 1.1920929e-7
                                    * (1 + fabs(point.wx) + fabs(point_top) + fabs(point_bottom) + dispcx + dispcy);
                                left = std::min(left, point.wx - guard);
                                right = std::max(right, point.wx + guard);
                                top = std::min(top, point_top - guard);
                                bottom = std::max(bottom, point_bottom + guard);
                            }
                            double low = _pi, high = -_pi;
                            const double north_top = surface_cos_altitude() - (dispcy - top) / surface_focal() * surface_sin_altitude();
                            const double north_bottom = surface_cos_altitude() - (dispcy - bottom) / surface_focal() * surface_sin_altitude();
                            bool certain = !(left <= dispcx && right >= dispcx
                                && std::min(north_top, north_bottom) <= 0 && std::max(north_top, north_bottom) >= 0);
                            for (double sx : {left, right})
                            {
                                for (double north : {north_top, north_bottom})
                                {
                                    const double bearing = atan2((sx - dispcx) / surface_focal(), north);
                                    low = std::min(low, bearing);
                                    high = std::max(high, bearing);
                                    certain &= std::isfinite(bearing);
                                }
                            }
                            if (certain && high - low < half_pi)
                            {
                                const auto middle = surface_coord(maximum_distance * .5, azimuth + (low + high) * .5);
                                const double angle = maximum_distance * (.5 + (high - low) * .5) / surface_radius
                                    + walking_padding + 1e-10;
                                uniform = surface.uniform_sample(middle.first, middle.second, angle, value);
                                land = uniform && !value.water;
                            }
                        }
                        if (land) saved_land += last - first;
                        else if (!uniform && !row.spans.empty() && !row.spans.back().uniform
                            && row.spans.back().last == first) row.spans.back().last = last;
                        else row.spans.push_back({first, last, uniform, value});
                        first = last;
                    }
                }
                saved_bounds_key = bounds_key;
                bounds_latitude = viewer_lat;
                bounds_longitude = viewer_lon;
                bounds_padding = walking_padding;
                saved_wave_horizon = min_hz_y_at_x;
            }
            water_stats.clipped_points = saved_clipped;
            water_stats.land_points = saved_land;
            const double min_crest = 0.25 - 0.20 * fmin(2.0, max_low_factor);
            const double previous_crest = min_crest * 0.8;
            for (const auto& row : wave_rows)
            {
                const double dist_m = row.distance;
                ImVec2 prev_pt;
                bool has_prev = false;
                size_t previous_end = 0;
                for (const auto& span : row.spans)
                {
                    if (span.first != previous_end) has_prev = false;
                    previous_end = span.last;
                    for (size_t si = span.first; si < span.last; ++si)
                    {
                        const auto& sample = row.points[si];
                        if (!wave_bounds_active && (!sample.visible
                            || sample.wy < min_hz_y_at_x[sample.column] - 2.0))
                        {
                            has_prev = false;
                            continue;
                        }
                        const double wx = sample.wx;
                        double wy = sample.wy;
                        const int ix_lookup = sample.column;
                        const double u_world = sample.u_world;
                        const double v_world = sample.v_world;
                        double phi1 = 0.6 * u_world + 0.3 * v_world - 2.4 * wave_t;
                        double phi2 = -0.3 * u_world + 0.7 * v_world - 1.8 * wave_t;
                        double wave_val = 0.6 * sin(phi1) + 0.4 * sin(phi2);
                        if (!span.uniform && !water_cpu_reference
                            && wave_val <= std::min(min_crest, previous_crest))
                        {
                            // This point can neither draw a crest nor start the next one.
                            has_prev = false;
                            continue;
                        }

                        double amp_px = sample.amplitude;
                        wy += wave_val * amp_px;
                        if (wy < min_hz_y_at_x[ix_lookup])
                        {
                            wy = min_hz_y_at_x[ix_lookup];
                        }

                        SurfaceSampler::Sample wave_sample;
                        if (span.uniform)
                        {
                            wave_sample = span.value;
                            ++water_stats.uniform_water_points;
                        }
                        else
                        {
                            const auto coord = ground_coord(wx, wy);
                            ++water_stats.samples;
                            if (performance_enabled(31)) wave_sample = surface.sample(coord.first, coord.second);
                            else
                            {
                                wave_sample.water = surface.water_at(coord.first, coord.second);
                                if (wave_sample.water) wave_sample.color = surface.color_at(coord.first, coord.second);
                            }
                        }
                        if (!wave_sample.water)
                        {
                            has_prev = false;
                            continue;
                        }
                        const RGB3 wave_rgb = wave_sample.color;

                        ImVec2 cur_pt(wx, wy);

                        if (has_prev && wave_val > min_crest)
                        {
                            double crest_fac = (wave_val - min_crest) / (1.0 - min_crest);
                            int cr = fmin(255.0, is_day * wave_rgb.r * 0.5 + 40.0 * crest_fac);
                            int cg = fmin(255.0, is_day * wave_rgb.g * 0.7 + 60.0 * crest_fac);
                            int cb = fmin(255.0, is_day * wave_rgb.b * 0.95 + 75.0 * crest_fac);
                            int ca = (int)(90.0 + 130.0 * crest_fac);

                            if (!glint_sources.empty())
                            {
                                double sparkle1 = 0.5 + 0.5 * sin(12.0 * u_world - 5.0 * wave_t);
                                double sparkle2 = 0.5 + 0.5 * sin(24.0 * u_world + 7.0 * v_world - 8.0 * wave_t);
                                double sparkle = 0.6 * sparkle1 + 0.4 * sparkle2;

                                for (const auto &gsrc : glint_sources)
                                {
                                    double dx_src = fabs(wx - gsrc.screen_x);
                                    double base_w = dispcx * fmax(0.04, fmin(0.20, 0.06 + 0.3 / fmax(1.0, dist_m * 0.1)));
                                    double glint_w = base_w * (1.0 + 1.2 * gsrc.low_factor);
                                    if (dx_src < glint_w * 2.5)
                                    {
                                        double g_factor = exp(-pow(dx_src / glint_w, 2.0));
                                        double sparkle_thresh = 0.50 - 0.25 * gsrc.low_factor;
                                        if (sparkle > sparkle_thresh)
                                        {
                                            double low_boost = 1.0 + 0.8 * gsrc.low_factor;
                                            double sp_int = (sparkle - sparkle_thresh) / (1.0 - sparkle_thresh);

                                            cr = fmin(255.0, cr + g_factor * gsrc.r * sp_int * low_boost * gsrc.intensity);
                                            cg = fmin(255.0, cg + g_factor * gsrc.g * sp_int * low_boost * gsrc.intensity);
                                            cb = fmin(255.0, cb + g_factor * gsrc.b * sp_int * low_boost * gsrc.intensity);
                                            ca = fmin(255.0, ca + g_factor * 130.0 * low_boost * gsrc.intensity);
                                        }
                                    }
                                }
                            }

                            ImU32 w_col = pressure_haze_color(haze, IM_COL32(cr, cg, cb, ca), dist_m);
                            float line_th = fmax(1.0f, (float)(1.5 / fmax(1.0, dist_m * 0.1)));
                            auto* waves = ImGui::GetBackgroundDrawList();
                            // Clip the stroke to the same pixel centers used for ground paint.
                            const bool certified_water = span.uniform && si != span.first;
                            const double dx = cur_pt.x - prev_pt.x, dy = cur_pt.y - prev_pt.y;
                            const double length_squared = dx * dx + dy * dy;
                            const double extent = line_th * .5 + .5;
                            const int left = std::max(0, int(floor(std::min(cur_pt.x, prev_pt.x) - extent)));
                            const int right = std::min(screen_w, int(ceil(std::max(cur_pt.x, prev_pt.x) + extent)));
                            const int top = std::max(0, int(floor(std::min(cur_pt.y, prev_pt.y) - extent)));
                            const int bottom = std::min(ground_height, int(ceil(std::max(cur_pt.y, prev_pt.y) + extent)));
                            for (int y = top; y < bottom; ++y)
                            {
                                for (int x = left; x < right; ++x)
                                {
                                    const double px = x + .5 - prev_pt.x, py = y + .5 - prev_pt.y;
                                    const double along = length_squared > 0
                                        ? std::clamp((px * dx + py * dy) / length_squared, 0.0, 1.0) : 0.0;
                                    const double coverage = std::clamp(extent - hypot(px - along * dx, py - along * dy), 0.0, 1.0);
                                    if (coverage == 0 || y + .5 < min_hz_y_at_x[x]) continue;
                                    if (!certified_water)
                                    {
                                        ++water_stats.samples;
                                        if (!ground_pixel_is_water(x, y)) continue;
                                    }
                                    const ImU32 alpha = static_cast<ImU32>((w_col >> IM_COL32_A_SHIFT) * coverage);
                                    waves->AddRectFilled(ImVec2(x, y), ImVec2(x + 1, y + 1),
                                        (w_col & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT));
                                }
                            }
                        }

                        prev_pt = cur_pt;
                        has_prev = wave_val > previous_crest;
                    }
                }
            }

        }
        if (!ocean_world && !gaseous && !faded)
        {
            RGB3 base_map_rgb = surface_sample(viewer_lat, viewer_lon);
            double P_surf = p ? p->get_surface_pressure() : 0.0;
            double T_surf = p ? p->estimate_surface_temperature() : 0.0;

            bool is_lava = (p && p->type == lavaworld);
            bool is_icy = (cel->type == icy)
                || (p && !uses_gaseous_map(p->type) && T_surf < 170.0 && base_map_rgb.r > 150 && base_map_rgb.b > 150);
            bool is_venus = !is_icy && !is_lava && p && uses_rocky_map(p->type)
                && (P_surf >= 4.0 * oneatm && T_surf >= 420.0);
            bool is_mars = !is_icy && !is_venus && !is_lava && p && uses_rocky_map(p->type)
                && (P_surf > 5.0 && P_surf < 0.3 * oneatm && T_surf > 130.0 && T_surf < 340.0);
            bool is_moon = !is_icy && !is_venus && !is_mars && !is_lava && p && uses_rocky_map(p->type)
                && (P_surf <= 50.0);

            // DO NOT USE mycenobj or cels[anything]->cenobj to find light center!
            // Center object and light center ARE NOT NECESSARILY the same object!
            // For example on the planets of 55 Cancri B, light center IS NOT cenobj and the resulting shadows would be wrong.
            CelestialObject *sun_obj = (whereami >= 0 ? cels[whereami]->get_light_center() : nullptr);
            double sun_elev = sun_obj ? sun_obj->Decl_as_radians(here) : 0.0;
            double sun_az_world = azimuth;
            if (sun_obj)
            {
                Point sun_pt = to_viewer_plane(sun_obj->tmprel);
                Point sun_horiz = rotate3D(sun_pt, center, yaxis, -azimuth_correction);
                sun_az_world = atan2(sun_horiz.x, sun_horiz.z);
            }

            double h_eye = shared_surface ? surface_eye : fmax(0.01, viewer_eye_height);
            double R_planet = shared_surface ? surface_radius : cel->get_equatorial_radius();
            if (R_planet <= 0)
            {
                R_planet = cel->volumetric_mean_radius;
            }
            if (R_planet <= 0)
            {
                R_planet = earth_radius;
            }

            double horizon_lift_rad = 0;
            if ((cel->typeclass() == class_planet || cel->typeclass() == class_moon) && !uses_gaseous_map(cel->type))
            {
                p = (Planet*)cel;
                horizon_lift_rad = shared_surface ? surface_lift : p->atmospheric_horizon_lift();
            }

            const double s_horizon = surface_range;
            const double scenery_bending = .5 / R_planet - surface_refraction.curvature;

            double cloud_coverage = 0;
            if (show_clouds && p)
            {
                if (p->overcast) cloud_coverage = 1;
                else if (p->cloud_map && p->cloud_map->is_complete())
                    cloud_coverage = p->cloud_map->color_at_bilinear(viewer_lat, viewer_lon).luminance() / 255.0;
            }
            const auto scenery_light = scenery_illumination(is_day, starlight, sun_elev, haze.sky_opacity, cloud_coverage);
            const double sun_light = scenery_light.direct;
            const double amb_light = scenery_light.ambient;

            if (show_terrain)
            {
                const double foreground_range = terrain_mesh ? std::min(surface_range, relief_start) : surface_range;
                const double local_elevation = mapped_skyline ? skyline_elevation(viewer_lat, viewer_lon) : 0;
                #if lavaworld_crust_fissures
                if (show_terrain)
                {
                    if (is_lava)
                    {
                        double wave_t = ImGui::GetTime();
                        double s_max = (s_horizon > 0.0) ? fmin(2500.0, s_horizon) : 1500.0;
                        int num_fissure_systems = 28;
                        const auto* cached_roots = PERF_P105 && !lava_static_reference
                            ? &lava_topology_cache().get(whereami, s_max) : nullptr;

                        auto project_ground_coord = [&](double xw, double yw, double zw, ImVec2 &out_pt, double &out_depth) -> bool
                        {
                            double d_horiz = sqrt(xw * xw + zw * zw);
                            double th_w = atan2(xw, zw);
                            double d_az = th_w - azimuth;
                            while (d_az > _pi)
                            {
                                d_az -= 2.0 * _pi;
                            }
                            while (d_az < -_pi)
                            {
                                d_az += 2.0 * _pi;
                            }

                            if (cos(d_az) <= 0.08)
                            {
                                return false;
                            }

                            double xc = d_horiz * sin(d_az);
                            double zc = d_horiz * cos(d_az);
                            double yc = yw;

                            double yc_rot = yc * surface_cos_altitude() - zc * surface_sin_altitude();
                            double zc_rot = yc * surface_sin_altitude() + zc * surface_cos_altitude();

                            if (zc_rot <= 0.35 || zc <= 0.1)
                            {
                                return false;
                            }

                            double fx = (xc / zc_rot) * zoom * dispcx + dispcx;
                            double fy = (-yc_rot / zc_rot) * zoom * dispcx + dispcy;

                            if (fx < -50.0 || fx > dispcx * 2.0 + 50.0 || fy < -50.0 || fy > dispcy * 2.0 + 50.0)
                            {
                                return false;
                            }

                            if (d_horiz >= foreground_range || !std::isfinite(base_distance(fx, fy)))
                            {
                                return false;
                            }

                            out_pt = ImVec2((float)fx, (float)fy);
                            out_depth = zc_rot;
                            return true;
                        };

                        for (int fi = 0; fi < num_fissure_systems; fi++)
                        {
                            const LavaRoot* root = cached_roots ? &(*cached_roots)[fi] : nullptr;
                            uint32_t fseed = (uint32_t)(whereami * 1013904223u + fi * 2246822519u + 0x8a35c);
                            if (root) fseed = root->seed;
                            else
                            {
                                fseed = ((fseed >> 16) ^ fseed) * 0x45d9f3b;
                                fseed = ((fseed >> 16) ^ fseed) * 0x45d9f3b;
                                fseed = (fseed >> 16) ^ fseed;
                            }

                            double u_ang = (double)(fseed & 0xFFFF) / 65535.0;
                            double u_dist = (double)((fseed >> 16) & 0x7FFF) / 32767.0;

                            double root_ang = root ? root->angle : u_ang * 2.0 * _pi;
                            double root_dist = root ? 0 : 2.2 + (s_max * 0.18) * pow(u_dist, 1.8);
                            double root_heading = root ? root->heading : root_ang + 1.25 + ((double)((fseed >> 8) & 0xFF) / 255.0 - 0.5) * 1.6;

                            double seg_len_base = root ? root->segment : (1.8 + 3.2 * ((double)(fseed & 0xFF) / 255.0)) * sqrt(root_dist / 6.0);
                            int num_trunk_segs = root ? root->count : 14 + (int)((fseed >> 4) % 6);

                            double cur_xw = root ? root->x : root_dist * sin(root_ang);
                            double cur_zw = root ? root->z : root_dist * cos(root_ang);
                            double cur_heading = root_heading;

                            double cur_d = root ? root->distance : sqrt(cur_xw * cur_xw + cur_zw * cur_zw);
                            double cur_yw = -h_eye - (cur_d * cur_d) / (2.0 * R_planet);

                            ImVec2 p_prev;
                            double depth_prev;
                            bool prev_valid = project_ground_coord(cur_xw, cur_yw, cur_zw, p_prev, depth_prev);

                            uint32_t walk_seed = fseed;

                            for (int si = 0; si < num_trunk_segs; si++)
                            {
                                const LavaStep* step = root ? &root->steps[si] : nullptr;
                                if (step) walk_seed = step->seed;
                                else
                                {
                                    walk_seed = ((walk_seed >> 16) ^ walk_seed) * 0x45d9f3b;
                                    walk_seed = ((walk_seed >> 16) ^ walk_seed) * 0x45d9f3b;
                                    walk_seed = (walk_seed >> 16) ^ walk_seed;
                                }

                                double u_turn = (double)(walk_seed & 0x7FFF) / 32767.0;
                                double u_len = (double)((walk_seed >> 15) & 0x7FFF) / 32767.0;

                                double deflection = (u_turn - 0.5) * (96.0 * fiftyseventh);
                                cur_heading += deflection;
                                double slen = seg_len_base * (0.65 + 0.70 * u_len);

                                double next_xw = step ? step->x : cur_xw + slen * sin(cur_heading);
                                double next_zw = step ? step->z : cur_zw + slen * cos(cur_heading);
                                double next_d = step ? step->distance : sqrt(next_xw * next_xw + next_zw * next_zw);
                                double next_yw = -h_eye - (next_d * next_d) / (2.0 * R_planet);

                                ImVec2 p_next;
                                double depth_next;
                                bool next_valid = project_ground_coord(next_xw, next_yw, next_zw, p_next, depth_next);

                                if (prev_valid && next_valid)
                                {
                                    double avg_depth = (depth_prev + depth_next) * 0.5;
                                    float base_w = (float)fmax(0.9, fmin(10.0, 7.5 / sqrt(fmax(0.5, avg_depth))));
                                    double pulse = 0.88 + 0.12 * sin(wave_t * 2.3 + fi * 0.9 + si * 0.35);

                                    // Incandescent outer margin (ember vermilion)
                                    ImU32 col_outer = IM_COL32((int)(210 * pulse), 45, 10, 165);
                                    ImGui::GetBackgroundDrawList()->AddLine(p_prev, p_next, col_outer, base_w * 2.2f);

                                    // Molten lava stream (fiery orange)
                                    ImU32 col_mid = IM_COL32((int)(255 * pulse), (int)(125 * pulse), 20, 230);
                                    ImGui::GetBackgroundDrawList()->AddLine(p_prev, p_next, col_mid, base_w * 1.3f);

                                    // White-hot golden incandescent core
                                    ImU32 col_core = IM_COL32(255, (int)(230 * pulse), (int)(140 * pulse), 255);
                                    ImGui::GetBackgroundDrawList()->AddLine(p_prev, p_next, col_core, base_w * 0.65f);
                                }

                                // Branching forks (lightning bolt branches)
                                if ((si == 3 || si == 7 || si == 11) && prev_valid)
                                {
                                    double branch_heading = cur_heading + ((si % 2 == 0) ? 1.0 : -1.0) * (42.0 * fiftyseventh);
                                    double b_xw = cur_xw;
                                    double b_zw = cur_zw;
                                    ImVec2 b_prev = p_prev;
                                    double b_depth_prev = depth_prev;
                                    bool b_prev_valid = true;

                                    uint32_t b_seed = walk_seed ^ 0x9e3779b9;
                                    int branch_segs = 5 + (si % 3);

                                    for (int bi = 0; bi < branch_segs; bi++)
                                    {
                                        const LavaPoint* point = step ? &step->branch[bi] : nullptr;
                                        if (point) b_seed = point->seed;
                                        else
                                        {
                                            b_seed = ((b_seed >> 16) ^ b_seed) * 0x45d9f3b;
                                            b_seed = ((b_seed >> 16) ^ b_seed) * 0x45d9f3b;
                                            b_seed = (b_seed >> 16) ^ b_seed;
                                        }

                                        double bu_turn = (double)(b_seed & 0x7FFF) / 32767.0;
                                        double bu_len = (double)((b_seed >> 15) & 0x7FFF) / 32767.0;
                                        branch_heading += (bu_turn - 0.5) * (70.0 * fiftyseventh);
                                        double b_slen = seg_len_base * 0.65 * (0.6 + 0.6 * bu_len);

                                        double b_next_xw = point ? point->x : b_xw + b_slen * sin(branch_heading);
                                        double b_next_zw = point ? point->z : b_zw + b_slen * cos(branch_heading);
                                        double b_next_d = point ? point->distance : sqrt(b_next_xw * b_next_xw + b_next_zw * b_next_zw);
                                        double b_next_yw = -h_eye - (b_next_d * b_next_d) / (2.0 * R_planet);

                                        ImVec2 b_next;
                                        double b_depth_next;
                                        bool b_next_valid = project_ground_coord(b_next_xw, b_next_yw, b_next_zw, b_next, b_depth_next);

                                        if (b_prev_valid && b_next_valid)
                                        {
                                            double b_avg_depth = (b_depth_prev + b_depth_next) * 0.5;
                                            float b_w = (float)fmax(0.7, fmin(6.5, 4.5 / sqrt(fmax(0.5, b_avg_depth))));
                                            double pulse = 0.88 + 0.12 * sin(wave_t * 2.3 + fi * 0.9 + bi * 0.4);

                                            ImU32 col_outer = IM_COL32((int)(195 * pulse), 40, 10, 140);
                                            ImGui::GetBackgroundDrawList()->AddLine(b_prev, b_next, col_outer, b_w * 1.8f);

                                            ImU32 col_mid = IM_COL32((int)(255 * pulse), (int)(110 * pulse), 15, 210);
                                            ImGui::GetBackgroundDrawList()->AddLine(b_prev, b_next, col_mid, b_w * 1.0f);

                                            ImU32 col_core = IM_COL32(255, (int)(220 * pulse), (int)(120 * pulse), 240);
                                            ImGui::GetBackgroundDrawList()->AddLine(b_prev, b_next, col_core, b_w * 0.5f);
                                        }

                                        b_xw = b_next_xw;
                                        b_zw = b_next_zw;
                                        b_prev = b_next;
                                        b_depth_prev = b_depth_next;
                                        b_prev_valid = b_next_valid;
                                    }

                                    // Glowing magma node at fork
                                    if (prev_valid)
                                    {
                                        float node_r = (float)fmax(1.2, fmin(5.5, 4.0 / sqrt(fmax(0.5, depth_prev))));
                                        ImU32 node_outer = IM_COL32(255, 110, 20, 180);
                                        ImU32 node_inner = IM_COL32(255, 235, 130, 240);
                                        ImGui::GetBackgroundDrawList()->AddCircleFilled(p_prev, node_r * 1.5f, node_outer);
                                        ImGui::GetBackgroundDrawList()->AddCircleFilled(p_prev, node_r * 0.7f, node_inner);
                                    }
                                }

                                cur_xw = next_xw;
                                cur_zw = next_zw;
                                cur_yw = next_yw;
                                p_prev = p_next;
                                depth_prev = depth_next;
                                prev_valid = next_valid;
                            }
                        }
                    }
                }
                #endif

                static std::vector<RockInstance> rocks;
                if (!performance_enabled(49)) rocks.clear();
                int num_rocks = 0;

                double grav = plant_gravity_scale(p ? p->estimate_surface_gravity() : 1);
                double presh = plant_pressure_scale(p ? p->get_surface_pressure()*inv_oneatm : 1);

                if (p)
                {
                    if (!p->plant_trunk_height)     p->plant_trunk_height       = PLANT_TRUNK_HEIGHT / grav;
                    if (!p->plant_trunk_width)      p->plant_trunk_width        = PLANT_TRUNK_WIDTH * grav;
                    if (!p->plant_crown_size)       p->plant_crown_size         = fmin(PLANT_CROWN_SIZE / presh, 10);
                    if (!p->plant_crown_oblateness) p->plant_crown_oblateness   = PLANT_CROWN_OBLATENESS * presh;
                }

                const double scenery_spacing = sqrt(_pi * ROCK_MAX_DIST * ROCK_MAX_DIST / ROCK_COUNT);
                const double crown_scale = p ? fmax(p->plant_trunk_width, p->plant_crown_size) : 0;
                const double canopy_margin = 2 * ROCK_MAX_SIZE * crown_scale + 0.1;
                const bool has_plants = p && surface.land_plants_allowed()
                    && (p->vegetation_r || p->vegetation_g || p->vegetation_b);
                // Reconstruct the preceding three weeks independently of frame rate or time seeks.
                const double tree_epoch = has_plants ? floor(simnow / 3600.0) * 3600.0 : 0;
                auto tree_climate_key = std::make_tuple(p, map, map ? map->gen : 0u, tree_epoch,
                    p ? p->temperature : 0.0, P_surf, p ? p->veg_min_temp : 0.0, p ? p->veg_max_temp : 0.0);
                static decltype(tree_climate_key) saved_tree_climate_key;
                static std::vector<LocalClimate> recent_tree_climates;
                if (has_plants && (recent_tree_climates.empty() || saved_tree_climate_key != tree_climate_key))
                {
                    recent_tree_climates.clear();
                    for (int sample = 0; sample < 8; ++sample)
                        recent_tree_climates.push_back(p->current_local_climate(true, tree_epoch - sample * 3 * oneday));
                    saved_tree_climate_key = tree_climate_key;
                }
                const double plant_range = PLANT_MAX_DIST;
                const double scenery_range = has_plants ? std::max(plant_range, double(ROCK_MAX_DIST)) : ROCK_MAX_DIST;
                static SurfaceSceneryCache scenery_cache;
                const auto &scenery = scenery_cache.update(R_planet, viewer_lat, viewer_lon,
                    scenery_range + canopy_margin, scenery_spacing, static_cast<std::uint64_t>(whereami), !performance_enabled(40));
                auto scenery_key = std::make_tuple(whereami, scenery_cache.generation(), R_planet, map,
                    local_surface_revision, generating_fic_texture, water_favorable, surface_radius, shore_displacement,
                    surface.has_measured_shore(),
                    p ? p->has_water : 0.0f, p ? p->type : cel->type,
                    p ? p->vegetation_r : 0, p ? p->vegetation_g : 0, p ? p->vegetation_b : 0,
                    crown_scale, scenery_range, has_plants, P_surf,
                    p ? p->veg_min_temp : 0.0, p ? p->veg_max_temp : 0.0, tree_epoch);
                static decltype(scenery_key) saved_scenery_key;
                static bool scenery_valid = false;
                static std::vector<bool> plant, bare_of_scenery, canopy_clear;
                static std::vector<RGB3> scenery_colors;
                static std::vector<TreeAppearance> tree_appearances;
                const bool retain_tree_density = horizon_fast_path(207) && has_plants && map
                    && map->is_complete() && !generating_fic_texture;
                if (!scenery_valid || saved_scenery_key != scenery_key)
                {
                    plant.assign(scenery.size(), false);
                    bare_of_scenery.assign(scenery.size(), false);
                    scenery_colors.resize(scenery.size());
                    tree_appearances.assign(scenery.size(), {});
                    static FrameScratch<double> canopy_scratch;
                    std::vector<double> local_canopy_radii;
                    auto& canopy_radii = frame_scratch_enabled()
                        ? canopy_scratch.acquire(whereami, dispcx * 2, dispcy * 2) : local_canopy_radii;
                    canopy_radii.assign(scenery.size(), 0);
                    static std::vector<double> tree_densities;
                    if (retain_tree_density)
                    {
                        // Density follows the original terrain and established habitat. The
                        // seasonal pass still checks current water, frost, and crown appearance.
                        auto density_key = std::make_tuple(p, map, map->instance_id(), map->gen, scenery_cache.generation(),
                            surface_radius, shore_displacement, surface_biomes, p->type, map->procedurally_generated,
                            p->has_water, p->m_bump_scale, p->vegetation_r, p->vegetation_g, p->vegetation_b,
                            p->veg_min_temp, p->veg_max_temp);
                        static decltype(density_key) saved_density_key = density_key;
                        if (saved_density_key != density_key || tree_densities.size() != scenery.size())
                        {
                            tree_densities.assign(scenery.size(), NAN);
                            saved_density_key = density_key;
                        }
                    }
                    for (size_t index = 0; index < scenery.size(); index++)
                    {
                        scenery_cache.project(index);
                        const auto &object = scenery[index];
                        if (map && map->active_caldera_at(object.latitude, object.longitude))
                        {
                            bare_of_scenery[index] = true;
                            continue;
                        }
                        if (performance_enabled(31))
                        {
                            const auto sample = surface.sample(object.latitude, object.longitude);
                            bare_of_scenery[index] = sample.water;
                            scenery_colors[index] = sample.color;
                        }
                        else
                        {
                            bare_of_scenery[index] = surface.water_at(object.latitude, object.longitude);
                            scenery_colors[index] = surface.color_at(object.latitude, object.longitude);
                        }
                        if (bare_of_scenery[index] || !has_plants) continue;
                        double density = retain_tree_density ? tree_densities[index] : NAN;
                        if (!std::isfinite(density))
                        {
                            density = surface.tree_density_at(object.latitude, object.longitude);
                            if (retain_tree_density) tree_densities[index] = density;
                        }
                        const double draw = (scenery_hash(object.id ^ 0x7665676574617465ULL) >> 11) * 0x1.0p-53;
                        plant[index] = draw < density;
                        if (plant[index])
                        {
                            tree_appearances[index] = surface.tree_appearance_at(object.latitude, object.longitude, recent_tree_climates);
                            canopy_radii[index] = crown_scale * scenery_size(object.seed, ROCK_MIN_SIZE, ROCK_MAX_SIZE);
                        }
                    }
                    canopy_clear = scenery_clearance(scenery, canopy_radii, R_planet);
                    saved_scenery_key = scenery_key;
                    scenery_valid = true;
                }
                rocks.reserve(scenery.size());

                auto projection_key = std::make_tuple(scenery_key, cel, map,
                    viewer_lat, viewer_lon, azimuth, altitude, zoom, dispcx, dispcy,
                    h_eye, R_planet, s_horizon, horizon_lift_rad, dittrsa, shore_displacement,
                    P_surf, terrain_mesh, foreground_range, show_terrain, horizon_terrain_cpu_reference, horizon_terrain_gpu_reference,
                    p ? p->plant_trunk_height : 0.0, p ? p->plant_trunk_width : 0.0,
                    p ? p->plant_crown_size : 0.0, p ? p->plant_crown_oblateness : 0.0,
                    performance_enabled(39), performance_enabled(40), performance_enabled(41), performance_enabled(43));
                static decltype(projection_key) saved_projection_key;
                static bool projection_valid = false;
                static std::vector<double> projection_columns;
                const bool reusable_projection = performance_enabled(49) && !scenery_cpu_reference
                    && map && map->gen && map->is_complete() && !generating_fic_texture;
                if (reusable_projection && projection_valid && projection_key == saved_projection_key
                    && min_hz_y_at_x == projection_columns)
                {
                    num_rocks = static_cast<int>(rocks.size());
                    ++scenery_projection_hits;
                }
                else
                {
                    rocks.clear();
                    const double bound_range = scenery_range + canopy_margin + 128;
                    const double bound_drop = bound_range * bound_range * (.5 / R_planet
                        + fabs(horizon_lift_rad) / fmax(1.0, s_horizon));
                    const double bound_height = ROCK_MAX_SIZE * (p ? fabs(p->plant_trunk_height)
                        + fabs(crown_scale * p->plant_crown_oblateness) : 1);
                    const auto& visible_scenery = scenery_cache.visible(azimuth, altitude,
                        -h_eye - bound_drop - bound_height, bound_height + bound_drop,
                        mapped_skyline || scenery_cpu_reference || !performance_enabled(39), false);

                    // Sedentary lifeforms when is_vegetation is true, otherwise surface rocks.
                    for (size_t index : visible_scenery)
                    {
                        if (bare_of_scenery[index] || !canopy_clear[index])
                        {
                            continue;
                        }
                        scenery_cache.project(index);
                        const SurfaceScenery &object = scenery[index];
                        const bool is_vegetation = plant[index];
                        const double rock_aspect = (is_vegetation && p)
                            ? (p->plant_trunk_height + crown_scale * p->plant_crown_oblateness)
                            : rock_aspect_ratio(object.seed, P_surf,
                                is_lava ? ROCK_ASPECT_LAVA : (is_icy ? ROCK_ASPECT_ICY : ROCK_ASPECT_DEFAULT));

                        const uint32_t rhash = object.seed;
                        double theta_world = performance_enabled(41) ? 0 : atan2(object.east, object.north);
                        const double squared_distance = object.east * object.east + object.north * object.north;
                        const double object_range = is_vegetation ? plant_range : ROCK_MAX_DIST;
                        const double limit = terrain_mesh ? std::min(object_range, foreground_range) : object_range;
                        if (performance_enabled(41) && !scenery_cpu_reference && (squared_distance < .0025 - 1e-12
                            || squared_distance > limit * limit + 1e-8)) continue;
                        const double dist_m = hypot(object.east, object.north);
                        if (dist_m < 0.05 || dist_m >= limit)
                        {
                            continue;
                        }
                        double arc_distance = dist_m;
                        if (R_planet < 100 * object_range)
                        {
                            const double lat_sine = sin((object.latitude - viewer_lat) * .5);
                            const double lon_sine = sin((object.longitude - viewer_lon) * .5);
                            const double half_chord = lat_sine * lat_sine + surface_cos_latitude()
                                * cos(object.latitude) * lon_sine * lon_sine;
                            if (half_chord >= .5) continue;
                            arc_distance = 2 * R_planet * asin(sqrt(std::max(0.0, half_chord)));
                        }
                        if (!mapped_skyline && !dittrsa && arc_distance > s_horizon) continue;

                        double rock_size = scenery_size(rhash, ROCK_MIN_SIZE, ROCK_MAX_SIZE);
                        const double ground_rise = mapped_skyline
                            ? skyline_elevation(object.latitude, object.longitude) - local_elevation : 0;

                        double rw = (rock_size / dist_m) * dispcx * zoom;
                        double rh = rw * rock_aspect;
                        if (rw < 1.5)
                        {
                            continue;
                        }

                        if (performance_enabled(41)) theta_world = atan2(object.east, object.north);

                        double sx = 0.0;
                        double sy = 0.0;
                        double crown_sx = 0.0;
                        double crown_sy = 0.0;
                        double crown_rx = 0.0;
                        double crown_ry = 0.0;
                        double trunk_w_top = 0.0;
                        double trunk_top_x = 0.0;
                        double trunk_top_y = 0.0;
                        double trunk_w_base = 0.0;
                        bool base_valid = false;
                        bool crown_above_eye = false;
                        double sort_dist = dist_m;

                        if (is_vegetation)
                        {
                            double canopy_h_m = rock_size * p->plant_trunk_height;
                            double curv_drop = (dist_m * dist_m) / (2.0 * R_planet);
                            double y_base_world = ground_rise - h_eye - curv_drop;
                            double y_crown_world = canopy_h_m + y_base_world;

                            if (s_horizon > 0.0)
                            {
                                double lift = scenery_bending * dist_m * dist_m;
                                y_base_world += lift;
                                y_crown_world += lift;
                            }

                            double d_az_obj = theta_world - azimuth;
                            crown_above_eye = y_crown_world > 0.0;
                            double sin_daz = sin(d_az_obj);
                            double cos_daz = cos(d_az_obj);

                            double x_cam = dist_m * sin_daz;
                            double z_horiz = dist_m * cos_daz;

                            double cos_alt = surface_cos_altitude();
                            double sin_alt = surface_sin_altitude();

                            double z_crown_cam = y_crown_world * sin_alt + z_horiz * cos_alt;
                            double y_crown_cam = y_crown_world * cos_alt - z_horiz * sin_alt;

                            const bool crown_visible = z_crown_cam >= .2;
                            if (crown_visible)
                            {
                                crown_sx = (x_cam / z_crown_cam) * dispcx * zoom + dispcx;
                                crown_sy = (-y_crown_cam / z_crown_cam) * dispcx * zoom + dispcy;
                                crown_rx = fmax(1.2, (rock_size * crown_scale / z_crown_cam) * dispcx * zoom);
                                const double crown_aspect = scenery_crown_aspect(dist_m, y_crown_world,
                                    p->plant_crown_oblateness);
                                crown_ry = fmax(1.0, crown_rx * crown_aspect);
                            }

                            // Attach the trunk to the lower pole of the crown in world space.
                            const double y_top_world = y_crown_world
                                - rock_size * crown_scale * fabs(p->plant_crown_oblateness);
                            double z_top_cam = y_top_world * sin_alt + z_horiz * cos_alt;
                            double y_top_cam = y_top_world * cos_alt - z_horiz * sin_alt;

                            double z_base_cam = y_base_world * sin_alt + z_horiz * cos_alt;
                            double y_base_cam = y_base_world * cos_alt - z_horiz * sin_alt;

                            base_valid = z_base_cam >= .2;
                            const bool top_visible = z_top_cam >= .2;
                            const bool trunk_visible = scenery_clip_trunk(y_base_cam, z_base_cam, y_top_cam, z_top_cam);
                            if (!crown_visible && !trunk_visible) continue;
                            if (trunk_visible)
                            {
                                trunk_top_x = (x_cam / z_top_cam) * dispcx * zoom + dispcx;
                                trunk_top_y = (-y_top_cam / z_top_cam) * dispcx * zoom + dispcy;
                                trunk_w_top = (rock_size * p->plant_trunk_width / z_top_cam) * dispcx * zoom;
                                trunk_w_top = fmax(1.0, fmin(dispcx * 0.8, trunk_w_top));
                                if (crown_visible && top_visible)
                                {
                                    scenery_crown_contact(crown_sx, crown_sy, trunk_w_top,
                                        crown_rx, crown_ry, trunk_top_x, trunk_top_y);
                                }
                                sx = (x_cam / z_base_cam) * dispcx * zoom + dispcx;
                                sy = (-y_base_cam / z_base_cam) * dispcx * zoom + dispcy;
                                trunk_w_base = (rock_size * p->plant_trunk_width / z_base_cam) * dispcx * zoom;
                                trunk_w_base = fmax(1.0, fmin(dispcx * 1.5, trunk_w_base));
                            }
                            else
                            {
                                base_valid = false;
                                sx = trunk_top_x = crown_sx;
                                sy = trunk_top_y = crown_sy;
                            }
                            if (!crown_visible)
                            {
                                crown_sx = trunk_top_x;
                                crown_sy = trunk_top_y;
                            }
                            sort_dist = crown_visible ? z_crown_cam : fmax(z_base_cam, z_top_cam);
                        }
                        else
                        {
                            double d_az_obj = theta_world - azimuth;
                            if (cos(d_az_obj) <= 0.1)
                            {
                                continue;
                            }

                            double delta = atan((h_eye - ground_rise) / dist_m) + (dist_m / (2.0 * R_planet));
                            if (s_horizon > 0.0)
                            {
                                delta -= scenery_bending * dist_m;
                            }
                            if (dittrsa)
                            {
                                delta = -delta;
                            }
                            Point pt_rock = rotate3D(zaxis, center, xaxis, delta);
                            pt_rock = rotate3D(pt_rock, center, yaxis, theta_world);

                            Cartesian2D cart(pt_rock, azimuth, altitude, zoom);
                            if (cart.x <= -1e10)
                            {
                                continue;
                            }

                            base_valid = true;
                            sx = cart.x * dispcx + dispcx;
                            sy = cart.y * dispcx + dispcy;
                            crown_sx = sx;
                            crown_sy = sy - rh;
                            crown_rx = rw * 0.5;
                            crown_ry = rh;
                            sort_dist = dist_m;
                        }

                        const double half_width = is_vegetation ? fmax(crown_rx, fmax(trunk_w_base, trunk_w_top) * .5) : crown_rx;
                        double min_x = fmin(sx, crown_sx) - half_width;
                        double max_x = fmax(sx, crown_sx) + half_width;
                        double min_y = fmin(sy, crown_sy - crown_ry);
                        if (is_vegetation) min_y = fmin(min_y, trunk_top_y);
                        double max_y = fmax(sy, crown_sy + crown_ry);
                        if (is_vegetation && trunk_w_top > 0)
                        {
                            min_x = fmin(min_x, trunk_top_x - half_width);
                            max_x = fmax(max_x, trunk_top_x + half_width);
                            max_y = fmax(max_y, trunk_top_y);
                        }

                        if (max_x < -80.0 || min_x > dispcx * 2.0 + 80.0 || max_y < -80.0 || min_y > dispcy * 2.0 + 80.0)
                        {
                            continue;
                        }

                        // Compare against the first surface hit along a ray through the top of the object.
                        const double foreground = visible_distance(crown_sx, min_y);
                        if (!dittrsa && (foreground + std::max(rock_size, arc_distance * .025) < arc_distance
                            || (!mapped_skyline && base_valid && !std::isfinite(base_distance(sx, sy)))))
                        {
                            continue;
                        }

                        if (surface_water && base_valid && sx >= 0 && sx < screen_w && sy >= 0 && sy < ground_height
                            && ground_pixel_is_water(static_cast<int>(sx), static_cast<int>(sy))) continue;

                        rocks.emplace_back();
                        #if PERF_P043
                        rocks[num_rocks].scenery_index = index;
                        #endif
                        rocks[num_rocks].crown_hidden = false;
                        rocks[num_rocks].dist = sort_dist;
                        rocks[num_rocks].ground_dist = dist_m;
                        rocks[num_rocks].ground_rise = ground_rise;
                        rocks[num_rocks].theta = theta_world;
                        rocks[num_rocks].screen_x = sx;
                        rocks[num_rocks].screen_y = sy;
                        rocks[num_rocks].crown_x = crown_sx;
                        rocks[num_rocks].crown_y = crown_sy;
                        rocks[num_rocks].crown_rx = crown_rx;
                        rocks[num_rocks].crown_ry = crown_ry;
                        rocks[num_rocks].trunk_w_top = trunk_w_top;
                        rocks[num_rocks].trunk_top_x = trunk_top_x;
                        rocks[num_rocks].trunk_top_y = trunk_top_y;
                        rocks[num_rocks].trunk_w_base = trunk_w_base;
                        rocks[num_rocks].width = rw;
                        rocks[num_rocks].height = rh;
                        rocks[num_rocks].size = rock_size;
                        rocks[num_rocks].opacity = 1.0;
                        rocks[num_rocks].seed_val = rhash;
                        rocks[num_rocks].base_valid = base_valid;
                        rocks[num_rocks].vegetation = is_vegetation;
                        rocks[num_rocks].crown_above_eye = crown_above_eye;
                        rocks[num_rocks].aspect = rock_aspect;
                        rocks[num_rocks].surface_color = scenery_colors[index];
                        rocks[num_rocks].foliage = tree_appearances[index].foliage;
                        rocks[num_rocks].snow = tree_appearances[index].snow;
                        num_rocks++;
                    }

                    #if PERF_P043
                    if (performance_enabled(43) && !scenery_cpu_reference)
                    {
                        static SceneryDepthOrder<RockInstance> depth_order;
                        static std::pair<int, size_t> saved_identity;
                        const auto identity = std::make_pair(whereami, scenery_cache.generation());
                        if (identity != saved_identity) depth_order.reset();
                        saved_identity = identity;
                        depth_order.sort(rocks, scenery.size());
                    }
                    else
                    #endif
                    {
                        std::sort(rocks.begin(), rocks.end(), [](const RockInstance& a, const RockInstance& b)
                        {
                            return a.dist > b.dist;
                        });
                    }

                    projection_valid = reusable_projection;
                    if (reusable_projection)
                    {
                        projection_columns = min_hz_y_at_x;
                        saved_projection_key = projection_key;
                    }
                }

                static SceneryCrownOcclusion crown_occlusion;
                crown_occlusion.reset(screen_w, static_cast<int>(dispcy * 2));
                for (int ri = num_rocks - 1; ri >= 0; --ri)
                {
                    RockInstance &object = rocks[ri];
                    if (!object.vegetation) continue;
                    if (object.crown_rx <= 0)
                    {
                        object.crown_hidden = true;
                        continue;
                    }
                    object.crown_hidden = crown_occlusion.covered(object.crown_x - object.crown_rx - 2,
                        object.crown_y - object.crown_ry - 2, object.crown_x + object.crown_rx + 2,
                        object.crown_y + object.crown_ry + 2);
                    if (!object.crown_hidden && object.width >= ROCK_PEBBLE_THRESH && object.opacity >= 1)
                    {
                        crown_occlusion.cover(object.crown_x, object.crown_y, object.crown_rx, object.crown_ry);
                    }
                }

                const int shadow_base_alpha = is_moon ? ROCK_SHADOW_ALPHA_MOON : (is_mars ? ROCK_SHADOW_ALPHA_MARS : (is_venus ? ROCK_SHADOW_ALPHA_VENUS : (is_lava ? 70 : ROCK_SHADOW_ALPHA_DEF)));
                const auto shadow_sources = scenery_shadow_lights(cel, sun_obj);
                scenery_shadow_stats.lights = shadow_sources.size();
                std::array<double, 3> total_light{};
                double total_flux = 0;
                for (const auto& source : shadow_sources)
                {
                    const double flux = source.flux * sin(source.elevation);
                    total_flux += flux;
                    for (int channel = 0; channel < 3; ++channel) total_light[channel] += flux * source.color[channel];
                }
                // A small diffuse component softens shadows without inventing a second direction.
                for (double& channel : total_light) channel += .04 * total_flux;
                if (!dittrsa && !shadow_sources.empty())
                {
                    ImDrawList* shadow_draw = ImGui::GetBackgroundDrawList();
                    shadow_draw->AddCallback(begin_scenery_shadow_blend, nullptr);
                    for (const auto& shadow_source : shadow_sources)
                    {
                        auto blocked = scenery_shadow_fraction(shadow_source.flux * sin(shadow_source.elevation),
                            shadow_source.color, total_light);
                        const double visibility = std::clamp(pow(total_flux * 2.5e-11, 1.0 / 5.5), 0.0, 1.0);
                        const double shadow_strength = shadow_base_alpha / 255.0 * visibility
                            * std::min(1.0, shadow_source.elevation * 2.5) * scenery_light.shadow;
                        double cos_alt = surface_cos_altitude();
                        double sin_alt = surface_sin_altitude();
                        double cos_az = cos(azimuth);
                        double sin_az = sin(azimuth);

                        for (int ri = 0; ri < num_rocks; ri++)
                        {
                            const RockInstance& rk = rocks[ri];
                            const bool is_vegetation = rk.vegetation;
                            const double opacity = shadow_strength * rk.opacity;
                            const double haze_distance = hypot(rk.ground_dist, h_eye);
                            const ImU32 shad_col = IM_COL32(255 * blocked[0] * opacity * haze.transmission(haze_distance, 0),
                                255 * blocked[1] * opacity * haze.transmission(haze_distance, 1),
                                255 * blocked[2] * opacity * haze.transmission(haze_distance, 2), 255);
                            if (rk.width < 3.0 || !rk.base_valid)
                            {
                                continue;
                            }

                            double rx = rk.screen_x;
                            double ry = rk.screen_y;
                            double rw = rk.width;

                            double actual_rock_h = rk.size * rk.aspect;
                            double L_shadow = actual_rock_h / fmax(0.12, tan(fmax(0.06, shadow_source.elevation)));
                            if (!is_vegetation)
                            {
                                L_shadow = fmin(rk.ground_dist * 1.5, L_shadow);
                            }
                            L_shadow = fmin(actual_rock_h * ROCK_SHADOW_MAX_MULT * 2.0, L_shadow);

                            double u_rock = rk.ground_dist * sin(rk.theta);
                            double v_rock = rk.ground_dist * cos(rk.theta);

                            double u_tip = u_rock - L_shadow * sin(shadow_source.azimuth);
                            double v_tip = v_rock - L_shadow * cos(shadow_source.azimuth);

                            double x_base_cam = u_rock * cos_az - v_rock * sin_az;
                            double z_base_horiz = u_rock * sin_az + v_rock * cos_az;

                            double curv_drop_rock = (rk.ground_dist * rk.ground_dist) / (2.0 * R_planet);
                            double y_base_world = rk.ground_rise - h_eye - curv_drop_rock;
                            if (s_horizon > 0.0)
                            {
                                y_base_world += scenery_bending * rk.ground_dist * rk.ground_dist;
                            }

                            double z_base_cam = y_base_world * sin_alt + z_base_horiz * cos_alt;
                            double y_base_cam = y_base_world * cos_alt - z_base_horiz * sin_alt;

                            double x_tip_cam = u_tip * cos_az - v_tip * sin_az;
                            double z_tip_horiz = u_tip * sin_az + v_tip * cos_az;

                            double dist_tip = sqrt(u_tip * u_tip + v_tip * v_tip);
                            double curv_drop_tip = (dist_tip * dist_tip) / (2.0 * R_planet);
                            double y_tip_world = rk.ground_rise - h_eye - curv_drop_tip;
                            if (s_horizon > 0.0)
                            {
                                y_tip_world += scenery_bending * dist_tip * dist_tip;
                            }

                            double z_tip_cam = y_tip_world * sin_alt + z_tip_horiz * cos_alt;
                            double y_tip_cam = y_tip_world * cos_alt - z_tip_horiz * sin_alt;

                            double tip_x = 0.0;
                            double tip_y = 0.0;
                            bool tip_valid = false;

                            if (z_tip_cam >= 0.2)
                            {
                                tip_x = (x_tip_cam / z_tip_cam) * dispcx * zoom + dispcx;
                                tip_y = (-y_tip_cam / z_tip_cam) * dispcx * zoom + dispcy;
                                tip_valid = true;
                            }
                            else if (z_base_cam > 0.2)
                            {
                                double t = (z_base_cam - 0.2) / (z_base_cam - z_tip_cam);
                                if (t > 0.0 && t <= 1.0)
                                {
                                    double x_clip = x_base_cam + t * (x_tip_cam - x_base_cam);
                                    double y_clip = y_base_cam + t * (y_tip_cam - y_base_cam);
                                    tip_x = (x_clip / 0.2) * dispcx * zoom + dispcx;
                                    tip_y = (-y_clip / 0.2) * dispcx * zoom + dispcy;
                                    tip_valid = true;
                                }
                            }

                            if (tip_valid)
                            {
                                double half_base_w = is_vegetation ? (rk.trunk_w_base * 0.5) : (rw * 0.45);
                                ImVec2 shad_pts[3];
                                shad_pts[0] = ImVec2(rx - half_base_w, ry);
                                shad_pts[1] = ImVec2(rx + half_base_w, ry);
                                shad_pts[2] = ImVec2(tip_x, tip_y);

                                const int first_vertex = shadow_draw->VtxBuffer.Size;
                                shadow_draw->AddTriangleFilled(shad_pts[0], shad_pts[1], shad_pts[2], shad_col);
                                ++scenery_shadow_stats.triangles;
                                // Encode coverage in RGB as the multiplicative blend ignores alpha.
                                for (int vertex = first_vertex; vertex < shadow_draw->VtxBuffer.Size; ++vertex)
                                {
                                    ImU32& color = shadow_draw->VtxBuffer[vertex].col;
                                    const unsigned coverage = (color >> IM_COL32_A_SHIFT) & 255;
                                    color = IM_COL32(((color >> IM_COL32_R_SHIFT) & 255) * coverage / 255,
                                        ((color >> IM_COL32_G_SHIFT) & 255) * coverage / 255,
                                        ((color >> IM_COL32_B_SHIFT) & 255) * coverage / 255, 255);
                                }
                            }
                        }
                    }
                    shadow_draw->AddCallback(end_scenery_shadow_blend, nullptr);
                    shadow_draw->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
                }

                const bool gpu_plants = prepare_scenery_gpu();
                PlantMeshView plant_view;
                plant_view.focal = dispcx * zoom;
                plant_view.center_x = dispcx; plant_view.center_y = dispcy;
                plant_view.sin_pitch = surface_sin_altitude(); plant_view.cos_pitch = surface_cos_altitude();
                plant_view.light = ImVec4(cos(sun_elev) * sin(sun_az_world - azimuth), sin(sun_elev),
                    cos(sun_elev) * cos(sun_az_world - azimuth), sun_light);
                plant_view.ambient = amb_light;
                plant_view.incident_color = ImVec4(incident_tint[0], incident_tint[1], incident_tint[2], 1);
                plant_view.airlight = ImVec4(haze.light[0] / 255.0f, haze.light[1] / 255.0f, haze.light[2] / 255.0f, 1);
                plant_view.redlight = false;
                #if PLANT_CROWN_TEXTURES
                plant_view.crown_textures = p && horizon_fast_path(202);
                if (p) plant_view.crown_texture = p->crown_texture_parameters();
                #endif
                // Subpixel crowns keep the silhouette path; solid geometry starts
                // where perspective and surface lighting become visible.
                const bool nearby_plants = has_plants && std::any_of(rocks.begin(), rocks.end(), [](const RockInstance& rock)
                {
                    return rock.vegetation && rock.crown_rx >= 12 && rock.width >= ROCK_PEBBLE_THRESH;
                });
                const bool mesh_plants = nearby_plants && prepare_plant_mesh_gpu(plant_view, terrain_raster.distances());
                ImDrawList *scenery_draw_list = ImGui::GetBackgroundDrawList();
                auto fade_scenery = [&](int first_vertex, double opacity, double distance)
                {
                    if (opacity >= 1.0 && !haze.active()) return;
                    // Every facet of one object shares its viewing distance.
                    const std::array<double, 3> transmission =
                    {
                        haze.transmission(distance, 0), haze.transmission(distance, 1), haze.transmission(distance, 2)
                    };
                    const ImU32 airlight = IM_COL32(haze.light[0], haze.light[1], haze.light[2], 255);
                    for (int vertex = first_vertex; vertex < scenery_draw_list->VtxBuffer.Size; ++vertex)
                    {
                        ImU32 &color = scenery_draw_list->VtxBuffer[vertex].col;
                        color = pressure_haze_blend(color, transmission, airlight);
                        const ImU32 alpha = static_cast<ImU32>(((color & IM_COL32_A_MASK)
                            >> IM_COL32_A_SHIFT) * opacity);
                        color = (color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
                    }
                };

                for (int ri = 0; ri < num_rocks; ri++)
                {
                    const RockInstance& rk = rocks[ri];
                    const bool is_vegetation = rk.vegetation;
                    // Foliage reflectance belongs to the vegetation, even where
                    // suitable habitat lies over rock-colored map pixels.
                    const auto stone = scenery_rock_color(rk.seed_val);
                    const RGB3 base_map_rgb = is_vegetation && p
                        ? RGB3(PLANT_TRUNK_COLOR_R + (p->vegetation_r - PLANT_TRUNK_COLOR_R) * rk.foliage,
                            PLANT_TRUNK_COLOR_G + (p->vegetation_g - PLANT_TRUNK_COLOR_G) * rk.foliage,
                            PLANT_TRUNK_COLOR_B + (p->vegetation_b - PLANT_TRUNK_COLOR_B) * rk.foliage)
                        : RGB3(stone[0], stone[1], stone[2]);
                    const double haze_distance = hypot(rk.ground_dist, h_eye);
                    if (is_vegetation && rk.crown_rx <= 0) ++clipped_plant_trunks;
                    const int first_vertex = scenery_draw_list->VtxBuffer.Size;
                    double rx = rk.screen_x;
                    double ry = rk.screen_y;
                    double rw = rk.width;
                    double rh = rk.height;

                    if (gpu_plants && !is_vegetation) flush_scenery_gpu();
                    const bool volume_plant = mesh_plants && is_vegetation
                        && (rk.crown_rx * rk.crown_ry) >= PLANT_VOLUME_THRESH
                        && rw >= ROCK_PEBBLE_THRESH;
                    if (mesh_plants && !volume_plant) flush_plant_mesh_gpu();
                    if (volume_plant)
                    {
                        if (gpu_plants) flush_scenery_gpu();
                        PlantMeshInstance plant;
                        const double angle = rk.theta - azimuth;
                        double base_height = rk.ground_rise - h_eye - rk.ground_dist * rk.ground_dist / (2 * R_planet);
                        if (s_horizon > 0) base_height += scenery_bending * rk.ground_dist * rk.ground_dist;
                        plant.base = ImVec4(rk.ground_dist * sin(angle), base_height,
                            rk.ground_dist * cos(angle), rk.size * p->plant_trunk_height);
                        const double radius = rk.size * crown_scale;
                        plant.dimensions = ImVec4(fmax(.001, radius), fmax(.001, radius * fabs(p->plant_crown_oblateness)),
                            fmax(.001, rk.size * p->plant_trunk_width * .5), fmax(.001, rk.size * p->plant_trunk_width * .38));
                        #if PLANT_CROWN_TEXTURES
                        const double texture_angle = azimuth + (rk.seed_val & 1023u) * (2 * _pi / 1024);
                        plant.texture_frame = ImVec4(cos(texture_angle), sin(texture_angle),
                            ((rk.seed_val >> 10) & 1023u) / 1024.0f, ((rk.seed_val >> 20) & 1023u) / 1024.0f);
                        #endif
                        plant.crown_color = IM_COL32(base_map_rgb.r, base_map_rgb.g, base_map_rgb.b, 255);
                        plant.trunk_color = IM_COL32(PLANT_TRUNK_COLOR_R, PLANT_TRUNK_COLOR_G, PLANT_TRUNK_COLOR_B, 255);
                        plant.season = ImVec4(rk.snow, 0, 0, 0);
                        plant.haze = ImVec4(haze.transmission(haze_distance, 0), haze.transmission(haze_distance, 1),
                            haze.transmission(haze_distance, 2), rk.opacity);
                        add_plant_mesh_gpu(plant, fmax(rk.crown_rx, rk.crown_ry));
                        continue;
                    }
                    if (rw < ROCK_PEBBLE_THRESH && (!is_vegetation || rk.crown_rx > 0))
                    {
                        if (is_vegetation && rk.crown_hidden) continue;
                        int pr, pg, pb;
                        if (is_vegetation)
                        {
                            // At subpixel crown sizes only the average snow-covered cap is visible.
                            const double snow = .22 * rk.snow;
                            const RGB3 vcol(base_map_rgb.r + (224 - base_map_rgb.r) * snow,
                                base_map_rgb.g + (240 - base_map_rgb.g) * snow,
                                base_map_rgb.b + (252 - base_map_rgb.b) * snow);
                            pr = fmin(255.0, vcol.r * (amb_light + sun_light * 0.4));
                            pg = fmin(255.0, vcol.g * (amb_light + sun_light * 0.4));
                            pb = fmin(255.0, vcol.b * (amb_light + sun_light * 0.4));
                        }
                        else if (is_lava)
                        {
                            pr = fmin(255.0, 38.0 * amb_light + 35.0);
                            pg = fmin(255.0, 24.0 * amb_light + 14.0);
                            pb = fmin(255.0, 20.0 * amb_light + 6.0);
                        }
                        else if (is_mars)
                        {
                            pr = fmin(255.0, (base_map_rgb.r * 0.55) * amb_light);
                            pg = fmin(255.0, (base_map_rgb.g * 0.55) * amb_light);
                            pb = fmin(255.0, (base_map_rgb.b * 0.55) * amb_light);
                        }
                        else
                        {
                            pr = fmin(255.0, (base_map_rgb.r * 0.6) * amb_light);
                            pg = fmin(255.0, (base_map_rgb.g * 0.6) * amb_light);
                            pb = fmin(255.0, (base_map_rgb.b * 0.6) * amb_light);
                        }
                        ImU32 peb_col = lit_scenery_color(pr, pg, pb, 255);
                        double px = is_vegetation ? rk.crown_x : rx;
                        double py = is_vegetation ? rk.crown_y : (ry - rh * 0.5);
                        if (gpu_plants && is_vegetation)
                        {
                            SceneryPlantGpu plant;
                            plant.crown = ImVec4(px, py, rw * .5f, rw * .5f);
                            plant.crown_color = pressure_haze_color(haze, peb_col, haze_distance);
                            plant.trunk_visible = 0;
                            add_scenery_plant_gpu(plant, true, true);
                        }
                        else ImGui::GetBackgroundDrawList()->AddCircleFilled(ImVec2(px, py), rw * 0.5f, peb_col);
                        fade_scenery(first_vertex, rk.opacity, haze_distance);
                        continue;
                    }

                    if (is_vegetation)
                    {
                        double d_az = sun_az_world - azimuth;
                        double sun_cos = cos(d_az + _pi);

                        const RGB3 veg_base = base_map_rgb;

                        double u_tint = (double)(rk.seed_val & 0xFF) / 255.0;
                        double tint_factor = 0.88 + 0.24 * u_tint;

                        double crown_rx = rk.crown_rx;
                        double crown_ry = rk.crown_ry;
                        double trunk_w_top = rk.trunk_w_top;
                        double trunk_w_base = rk.trunk_w_base;

                        double cx = rk.crown_x;
                        double cy = rk.crown_y;
                        double bx = rk.screen_x;
                        double by = rk.screen_y;
                        double top_x = rk.trunk_top_x;
                        double top_y = rk.trunk_top_y;

                        double trunk_w_bot = trunk_w_base;

                        // If the trunk base is below the viewport, clip its bottom vertices along trunk axis
                        double clip_bottom = dispcy * 2.0 + 40.0;
                        if (by > clip_bottom && by > top_y)
                        {
                            double t = (clip_bottom - top_y) / (by - top_y);
                            bx = top_x + (bx - top_x) * t;
                            by = clip_bottom;
                            trunk_w_bot = trunk_w_top + (trunk_w_base - trunk_w_top) * t;
                        }

                        // Vector along trunk from base to crown
                        double tdir_x = top_x - bx;
                        double tdir_y = top_y - by;
                        double tdir_len = sqrt(tdir_x * tdir_x + tdir_y * tdir_y);

                        // Brown-gray stalk/trunk with directional lighting
                        double trunk_light = amb_light * 0.70 + sun_light * 2.3 * fmax(0.15, (0.60 + 0.40 * sun_cos));
                        int tr = fmin(255.0, PLANT_TRUNK_COLOR_R * trunk_light);
                        int tg = fmin(255.0, PLANT_TRUNK_COLOR_G * trunk_light);
                        int tb = fmin(255.0, PLANT_TRUNK_COLOR_B * trunk_light);
                        ImU32 trunk_col = lit_scenery_color(tr, tg, tb, 255);

                        // Oblate spheroid crown in vegetation color at the top of the stalk
                        double crown_light = amb_light * 0.65 + sun_light * 2.5 * fmax(0.15, (0.55 + 0.45 * sun_cos));
                        int cr = fmin(255.0, veg_base.r * tint_factor * crown_light);
                        int cg = fmin(255.0, veg_base.g * tint_factor * crown_light);
                        int cb = fmin(255.0, veg_base.b * tint_factor * crown_light);
                        ImU32 crown_col = lit_scenery_color(cr, cg, cb, 255);
                        const ImU32 snow_col = lit_scenery_color(fmin(255.0, 224 * crown_light),
                            fmin(255.0, 240 * crown_light), fmin(255.0, 252 * crown_light), 255);
                        SceneryPlantGpu gpu_plant;
                        gpu_plant.crown = ImVec4(cx, cy, crown_rx, crown_ry);
                        gpu_plant.crown_color = pressure_haze_color(haze, crown_col, haze_distance);
                        gpu_plant.trunk_color = pressure_haze_color(haze, trunk_col, haze_distance);
                        gpu_plant.snow_color = pressure_haze_color(haze, snow_col, haze_distance);
                        gpu_plant.snow = rk.snow;
                        if (rk.opacity < 1)
                        {
                            for (ImU32* color : {&gpu_plant.crown_color, &gpu_plant.trunk_color, &gpu_plant.snow_color})
                            {
                                const ImU32 alpha = static_cast<ImU32>(((*color & IM_COL32_A_MASK)
                                    >> IM_COL32_A_SHIFT) * rk.opacity);
                                *color = (*color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
                            }
                        }
                        gpu_plant.crown_visible = rk.crown_hidden ? 0 : 1;
                        gpu_plant.trunk_visible = 0;
                        const auto draw_crown = [&]()
                        {
                            if (rk.crown_hidden || gpu_plants) return;
                            draw_scenery_crown(scenery_draw_list,
                                ImVec2(cx, cy),
                                ImVec2((float)crown_rx, (float)crown_ry),
                                crown_col, snow_col, rk.snow);
                        };

                        if (rk.crown_above_eye) draw_crown();

                        if (tdir_len > 1.0 && trunk_w_top > 0.0)
                        {
                            double ux = tdir_x / tdir_len;
                            double uy = tdir_y / tdir_len;
                            // Perpendicular normal to trunk vector
                            double nx = -uy;
                            double ny = ux;

                            ImVec2 trunk_pts[4];
                            trunk_pts[0] = ImVec2(bx - nx * trunk_w_bot * 0.50, by - ny * trunk_w_bot * 0.50);
                            trunk_pts[1] = ImVec2(top_x - nx * trunk_w_top * 0.38, top_y - ny * trunk_w_top * 0.38);
                            trunk_pts[2] = ImVec2(top_x + nx * trunk_w_top * 0.38, top_y + ny * trunk_w_top * 0.38);
                            trunk_pts[3] = ImVec2(bx + nx * trunk_w_bot * 0.50, by + ny * trunk_w_bot * 0.50);
                            if (gpu_plants)
                            {
                                std::copy(trunk_pts, trunk_pts + 4, gpu_plant.trunk);
                                gpu_plant.trunk_visible = 1;
                            }
                            else ImGui::GetBackgroundDrawList()->AddConvexPolyFilled(trunk_pts, 4, trunk_col);
                        }

                        if (!rk.crown_above_eye) draw_crown();
                        if (gpu_plants && (gpu_plant.crown_visible || gpu_plant.trunk_visible))
                            add_scenery_plant_gpu(gpu_plant, rk.crown_above_eye);
                    }
                    else
                    {
                        // Solar direction relative to camera azimuth
                        double d_az = sun_az_world - azimuth;
                        double sun_cos = cos(d_az);
                        double sun_sin = sin(d_az);

                        double br, bg, bb;

                        if (is_lava)
                        {
                            br = 34.0;
                            bg = 28.0;
                            bb = 30.0;
                        }
                        else
                        {
                            br = base_map_rgb.r * 0.6;
                            bg = base_map_rgb.g * 0.6;
                            bb = base_map_rgb.b * 0.6;
                        }

                        double sun_mult = is_moon ? 2.0 : (is_mars ? 1.5 : (is_icy ? 1.6 : 1.4));
                        double amb_mult = is_moon ? 0.35 : 0.55;

                        RockShape local_shape;
                        const RockShape* shape;
                        if (PERF_P101 && !rock_mesh_reference)
                        {
                            shape = &rock_mesh_cache().get(rk.seed_val);
                        }
                        else
                        {
                            local_shape = build_rock_shape(rk.seed_val);
                            shape = &local_shape;
                        }

                        static const int rock_dome_faces[40][3] =
                        {
                            {0, 8, 6},   {1, 6, 7},   {2, 7, 8},   {6, 8, 7},
                            {0, 10, 8},  {2, 8, 9},   {3, 9, 10},  {8, 10, 9},
                            {0, 12, 10}, {3, 10, 11}, {4, 11, 12}, {10, 12, 11},
                            {0, 14, 12}, {4, 12, 13}, {5, 13, 14}, {12, 14, 13},
                            {0, 6, 14},  {5, 14, 15}, {1, 15, 6},  {14, 6, 15},
                            {1, 7, 17},  {2, 16, 7},  {7, 16, 17}, {1, 17, 18},
                            {2, 9, 20},  {3, 19, 9},  {9, 19, 20}, {2, 20, 16},
                            {3, 11, 22}, {4, 21, 11}, {11, 21, 22},{3, 22, 19},
                            {4, 13, 24}, {5, 23, 13}, {13, 23, 24},{4, 24, 21},
                            {5, 15, 25}, {1, 18, 15}, {15, 18, 25},{5, 25, 23}
                        };

                        const double cos_y = shape->cos_y, sin_y = shape->sin_y;
                        const double scale_x = rw * 0.5 * shape->scale_x;
                        const double scale_z = rw * 0.5 * shape->scale_z;
                        const double scale_y = rh * shape->scale_y;
                        const double tilt_x = shape->tilt_x, tilt_z = shape->tilt_z;

                        // Viewer depression angle looking down at ground at rock distance
                        double alpha = atan2(h_eye, rk.ground_dist);
                        double cos_a = cos(alpha);
                        double sin_a = sin(alpha);

                        // Direction vector towards the sun in camera space (tilted by alpha)
                        double sun_cam_x = sun_sin;
                        double sun_h_y = sin(fmax(0.0, sun_elev));
                        double sun_h_z = -sun_cos;
                        double sun_cam_y = sun_h_y * cos_a + sun_h_z * sin_a;
                        double sun_cam_z = -sun_h_y * sin_a + sun_h_z * cos_a;
                        double sun_cam_len = sqrt(sun_cam_x * sun_cam_x + sun_cam_y * sun_cam_y + sun_cam_z * sun_cam_z);
                        if (sun_cam_len > 1e-6)
                        {
                            sun_cam_x /= sun_cam_len;
                            sun_cam_y /= sun_cam_len;
                            sun_cam_z /= sun_cam_len;
                        }

                        struct CamVertex
                        {
                            double x;
                            double y;
                            double z;
                        };

                        CamVertex cam_v[26];
                        ImVec2 screen_v[26];

                        for (int vi = 0; vi < 26; vi++)
                        {
                            const double vx = shape->vertices[vi][0];
                            const double vy = shape->vertices[vi][1];
                            const double vz = shape->vertices[vi][2];

                            // Rotate around Y axis (yaw) and scale
                            double rx_ = (vx * cos_y + vz * sin_y) * scale_x;
                            double rz_ = (-vx * sin_y + vz * cos_y) * scale_z;
                            double ry_ = vy * scale_y + (rx_ * tilt_x + rz_ * tilt_z);
                            if (ry_ < 0.0)
                            {
                                ry_ = 0.0;
                            }

                            // Camera depression transform
                            double xc = rx_;
                            double yc = ry_ * cos_a - rz_ * sin_a;
                            double zc = ry_ * sin_a + rz_ * cos_a;

                            cam_v[vi].x = xc;
                            cam_v[vi].y = yc;
                            cam_v[vi].z = zc;

                            screen_v[vi] = ImVec2((float)(rx + xc), (float)(ry - yc));
                        }

                        struct RockFacet
                        {
                            double depth;
                            ImVec2 p0;
                            ImVec2 p1;
                            ImVec2 p2;
                            ImU32 col;
                        };

                        RockFacet facets_to_draw[40];
                        int facet_count = 0;

                        for (int fi = 0; fi < 40; fi++)
                        {
                            int idx0 = rock_dome_faces[fi][0];
                            int idx1 = rock_dome_faces[fi][1];
                            int idx2 = rock_dome_faces[fi][2];

                            const CamVertex& v0 = cam_v[idx0];
                            const CamVertex& v1 = cam_v[idx1];
                            const CamVertex& v2 = cam_v[idx2];

                            double e1x = v1.x - v0.x;
                            double e1y = v1.y - v0.y;
                            double e1z = v1.z - v0.z;

                            double e2x = v2.x - v0.x;
                            double e2y = v2.y - v0.y;
                            double e2z = v2.z - v0.z;

                            // Cross product (outward normal)
                            double nx = e1y * e2z - e1z * e2y;
                            double ny = e1z * e2x - e1x * e2z;
                            double nz = e1x * e2y - e1y * e2x;

                            double nlen = sqrt(nx * nx + ny * ny + nz * nz);
                            if (nlen < 1e-6)
                            {
                                continue;
                            }

                            nx /= nlen;
                            ny /= nlen;
                            nz /= nlen;

                            // Backface culling: front-facing facets have normal pointing towards viewer (nz > 0)
                            if (nz <= 0.001)
                            {
                                continue;
                            }

                            double dot_sun = fmax(0.0, nx * sun_cam_x + ny * sun_cam_y + nz * sun_cam_z);
                            double sky_fac = 0.80 + 0.35 * fmax(0.0, ny);
                            sky_fac += (1 - sky_fac) * .8 * scenery_light.cloud;
                            double light_fac = amb_light * amb_mult * sky_fac + sun_light * sun_mult * dot_sun;

                            int cr = fmin(255.0, br * light_fac);
                            int cg = fmin(255.0, bg * light_fac);
                            int cb = fmin(255.0, bb * light_fac);

                            #if lavaworld_crust_fissures
                            if (show_terrain)
                            {
                                if (is_lava)
                                {
                                    double ground_glow = fmax(0.0, -ny * 0.85 + 0.15);
                                    cr = (int)fmin(255.0, cr + 255.0 * 0.80 * ground_glow);
                                    cg = (int)fmin(255.0, cg + 110.0 * 0.65 * ground_glow);
                                    cb = (int)fmin(255.0, cb + 20.0 * 0.40 * ground_glow);
                                }
                            }
                            #endif
                            ImU32 fcol = lit_scenery_color(cr, cg, cb, 255);

                            facets_to_draw[facet_count].depth = (v0.z + v1.z + v2.z) / 3.0;
                            facets_to_draw[facet_count].p0 = screen_v[idx0];
                            facets_to_draw[facet_count].p1 = screen_v[idx1];
                            facets_to_draw[facet_count].p2 = screen_v[idx2];
                            facets_to_draw[facet_count].col = fcol;
                            facet_count++;
                        }

                        // Painter's algorithm sort: draw farther facets before nearer ones
                        std::sort(facets_to_draw, facets_to_draw + facet_count, [](const RockFacet& a, const RockFacet& b)
                        {
                            return a.depth < b.depth;
                        });

                        // Separate triangle fringes create long miter spikes at acute vertices.
                        // Opaque mesh facets share edges; rasterize them without polygon AA fringes.
                        ImDrawList* rock_draw_list = ImGui::GetBackgroundDrawList();
                        const ImDrawListFlags rock_draw_flags = rock_draw_list->Flags;
                        rock_draw_list->Flags &= ~ImDrawListFlags_AntiAliasedFill;
                        for (int fi = 0; fi < facet_count; fi++)
                        {
                            rock_draw_list->AddTriangleFilled(
                                facets_to_draw[fi].p0,
                                facets_to_draw[fi].p1,
                                facets_to_draw[fi].p2,
                                facets_to_draw[fi].col);
                        }
                        rock_draw_list->Flags = rock_draw_flags;

                        #if lavaworld_crust_fissures
                        if (show_terrain)
                        {
                            if (is_lava && rw >= 4.0 && rk.base_valid)
                            {
                                float rim_rx = (float)(rw * 0.46);
                                float rim_ry = (float)fmax(1.0, rw * 0.10);
                                ImU32 rim_outer = IM_COL32(255, 105, 20, 160);
                                ImU32 rim_inner = IM_COL32(255, 230, 90, 210);
                                ImGui::GetBackgroundDrawList()->AddEllipseFilled(
                                    ImVec2((float)rx, (float)ry),
                                    ImVec2(rim_rx, rim_ry),
                                    rim_outer);
                                ImGui::GetBackgroundDrawList()->AddEllipseFilled(
                                    ImVec2((float)rx, (float)ry),
                                    ImVec2(rim_rx * 0.65f, rim_ry * 0.55f),
                                    rim_inner);
                            }
                        }
                        #endif
                    }
                    fade_scenery(first_vertex, rk.opacity, haze_distance);
                }
                if (gpu_plants) flush_scenery_gpu();
                if (mesh_plants) flush_plant_mesh_gpu();
            }
        }

        double hzbrt = _lum_r_comp*rgb.r + _lum_g_comp*rgb.g + _lum_b_comp*rgb.b;
        ImU32 mkrcol = (hzbrt >= 144) ? IM_COL32(0,0,0,255) : global_style.conslbl_color;
        const int hz_nodes_sixteenth = hznodes / 16;
        if (show_grid) for (i = 0; i < 16; i++) if (draw_marker[j = i*hz_nodes_sixteenth])
        {
            #if cache_labels
            DrawLabel llbl;
            llbl.font = global_font;
            llbl.fontsz = global_font_size * 1.1;
            llbl.pos = ImVec2(hz_dx[j], hz_dy[j]);
            llbl.color = mkrcol;
            llbl.text = compass[i];
            labels2draw.push_back(llbl);
            if (hzbrt >= 144)
            {
                llbl.pos = ImVec2(hz_dx[j]-1, hz_dy[j]);
                labels2draw.push_back(llbl);
            }
            #else
            ImGui::GetBackgroundDrawList()->AddText(ImVec2(hz_dx[j], hz_dy[j]), mkrcol, compass[i]);
            if (hzbrt >= 144) ImGui::GetBackgroundDrawList()->AddText(ImVec2(hz_dx[j]-1, hz_dy[j]), mkrcol, compass[i]);
            #endif
        }

        #if lavaworld_rock_rain
        if (show_terrain)
        {
            if (p && p->type == lavaworld)
            {
                double t_rain = ImGui::GetTime();
                double h_eye = shared_surface ? surface_eye : fmax(0.01, viewer_eye_height);
                uint32_t rain_seed = (uint32_t)(whereami * 1013904223u + 0x5a17e);
                int num_particles = 320;
                const auto* cached_particles = PERF_P105 && !lava_static_reference
                    ? &lava_particle_cache().get(whereami) : nullptr;

                for (int pi = 0; pi < num_particles; pi++)
                {
                    const LavaParticle* particle = cached_particles ? &(*cached_particles)[pi] : nullptr;
                    uint32_t phash = 0;
                    if (!particle)
                    {
                        phash = rain_seed + (uint32_t)pi * 2246822519u;
                        phash = ((phash >> 16) ^ phash) * 0x45d9f3b;
                        phash = ((phash >> 16) ^ phash) * 0x45d9f3b;
                        phash = (phash >> 16) ^ phash;
                    }

                    double u0 = particle ? particle->u0 : (double)(phash & 0x3FFF) / 16383.0;
                    double u1 = particle ? particle->u1 : (double)((phash >> 14) & 0x3FFF) / 16383.0;
                    double u2 = particle ? particle->u2 : (double)((phash >> 20) & 0xFF) / 255.0;
                    double u3 = particle ? particle->u3 : (double)((phash >> 8) & 0xFF) / 255.0;

                    // 3D cylindrical/spherical field around the observer
                    double p_theta = u0 * 2.0 * _pi;
                    double p_dist = particle ? particle->distance : 1.2 + 38.0 * sqrt(u1);

                    double fall_speed = particle ? particle->speed : 7.0 + 15.0 * u2;
                    double span_h = 28.0;
                    double y_ground = -h_eye;
                    double cur_y = y_ground + fmod(u3 * span_h - t_rain * fall_speed - y_ground, span_h);
                    while (cur_y < y_ground)
                    {
                        cur_y += span_h;
                    }

                    // World position including thermal updraft waver
                    double drift_amp = particle ? particle->drift : 0.25 + 0.45 * u2;
                    double xw = (particle ? particle->x : p_dist * sin(p_theta)) + sin(t_rain * 2.2 + u0 * 6.28) * drift_amp;
                    double zw = (particle ? particle->z : p_dist * cos(p_theta)) + cos(t_rain * 2.2 + u0 * 6.28) * drift_amp;
                    double yw = cur_y;

                    // Transform to camera coordinates: rotates with azimuth
                    double th_w = atan2(xw, zw);
                    double d_az = th_w - azimuth;
                    while (d_az > _pi)
                    {
                        d_az -= 2.0 * _pi;
                    }
                    while (d_az < -_pi)
                    {
                        d_az += 2.0 * _pi;
                    }

                    if (cos(d_az) <= 0.05)
                    {
                        continue;
                    }

                    double d_horiz = sqrt(xw * xw + zw * zw);
                    double xc = d_horiz * sin(d_az);
                    double zc = d_horiz * cos(d_az);
                    double yc = yw;

                    // Pitch with camera altitude
                    double yc_rot = yc * surface_cos_altitude() - zc * surface_sin_altitude();
                    double zc_rot = yc * surface_sin_altitude() + zc * surface_cos_altitude();

                    if (zc_rot <= 0.35 || zc <= 0.1)
                    {
                        continue;
                    }

                    double sx_head = (xc / zc_rot) * zoom * dispcx + dispcx;
                    double sy_head = (-yc_rot / zc_rot) * zoom * dispcx + dispcy;

                    if (sx_head < -30.0 || sx_head > dispcx * 2.0 + 30.0 ||
                        sy_head < -30.0 || sy_head > dispcy * 2.0 + 30.0)
                    {
                        continue;
                    }

                    // Perspective streak tail
                    double streak_dt = 0.038;
                    double yw_tail = yw + fall_speed * streak_dt;
                    double yc_tail_rot = yw_tail * surface_cos_altitude() - zc * surface_sin_altitude();
                    double zc_tail_rot = yw_tail * surface_sin_altitude() + zc * surface_cos_altitude();

                    if (zc_tail_rot <= 0.30)
                    {
                        continue;
                    }

                    double sx_tail = (xc / zc_tail_rot) * zoom * dispcx + dispcx;
                    double sy_tail = (-yc_tail_rot / zc_tail_rot) * zoom * dispcx + dispcy;

                    int p_type = pi % 8;
                    float pt_sz;
                    int r_c, g_c, b_c, a_c;

                    if (p_type < 4)
                    {
                        // Fine mineral dust / volcanic ash embers
                        pt_sz = (float)fmax(0.7, fmin(3.5, 1.8 / (zc_rot * 0.30)));
                        r_c = 245;
                        g_c = (int)(90 + 40 * u2);
                        b_c = 15;
                        a_c = (int)(120 + 70 * u0);
                    }
                    else if (p_type < 7)
                    {
                        // Glowing molten rock droplets / enstatite precipitation
                        pt_sz = (float)fmax(1.0, fmin(5.0, 2.8 / (zc_rot * 0.28)));
                        r_c = 255;
                        g_c = (int)(155 + 55 * u2);
                        b_c = 35;
                        a_c = (int)(170 + 75 * u0);
                    }
                    else
                    {
                        // Incandescent liquid iron / silicate pellets
                        pt_sz = (float)fmax(1.4, fmin(7.0, 4.0 / (zc_rot * 0.25)));
                        r_c = 255;
                        g_c = 230;
                        b_c = 130;
                        a_c = 235;
                    }

                    ImU32 pcol = IM_COL32(r_c, g_c, b_c, a_c);
                    ImVec2 p_head((float)sx_head, (float)sy_head);
                    ImVec2 p_tail((float)sx_tail, (float)sy_tail);

                    ImGui::GetBackgroundDrawList()->AddLine(p_tail, p_head, pcol, pt_sz);
                    ImGui::GetBackgroundDrawList()->AddCircleFilled(p_head, pt_sz * 0.75f, pcol);

                    if (p_type >= 7)
                    {
                        ImU32 core_col = IM_COL32(255, 255, 210, 255);
                        ImGui::GetBackgroundDrawList()->AddCircleFilled(p_head, pt_sz * 0.40f, core_col);
                    }

                    // Molten ground impact spark
                    if (cur_y < y_ground + 0.35)
                    {
                        float spark_r = (float)fmax(0.8, fmin(4.5, 3.2 / (zc_rot * 0.35)));
                        ImU32 spark_col = IM_COL32(255, 175, 50, (int)(180 * (1.0 - (cur_y - y_ground) / 0.35)));
                        ImGui::GetBackgroundDrawList()->AddCircle(p_head, spark_r, spark_col, 8, 1.2f);
                    }
                }
            }
        }
        #endif

        #if planetary_rain
        if (show_terrain)
        {
            draw_planetary_rain(p);
        }
        #endif
    }
}

void draw_sky_gradient()
{
    sky_grad.clear();
    sky_mag_shift = 0;
    if (whtbkgd) return;
    // See find_horizon(): this is only ever called in horizon mode, which does not by itself
    // guarantee there is a world underfoot.
    if (whereami < 0 || !cels[whereami]) return;
    if (cels[whereami]->typeclass() == class_planet || cels[whereami]->typeclass() == class_moon)
    {
        Planet *p = (Planet*)cels[whereami];
        if (uses_gaseous_map(p->type)) return;
        if (const double pressure = observer_pressure(p); pressure > 0)
        {
            float city_lights = 0;
            if (cels[whereami]->night_map)
            {
                RGB3 rgb = cels[whereami]->night_map->color_at(viewer_lat, viewer_lon);
                if (rgb.r > 0.7*rgb.b) city_lights = rgb.r;
            }

            const double skylight = fmin(1, atmospheric_daylight() + starlight + 0.00125 * city_lights);
            const bool mineral = show_terrain && lavaworld_mineral_sky && p->type == lavaworld;
            // Fade the sky as the column above the observer thins, even at noon.
            const double column = std::min(1.0, pressure / p->get_surface_pressure());
            const double a = column * (p->overcast ? 1.0 : fmin(1, mineral
                ? pow(pressure, 0.08) * 0.82 + 0.20 : pow(pressure, 0.1) * skylight));
            // A nearly transparent atmosphere contributes very little glare, even with a bright Sun.
            sky_mag_shift = -10 * fmin(skylight, a);
            if (dragging) return;

            double r, g, b;
            if (mineral)
            {
                // Scorched bronze / burnt amber mineral vapor sky
                // Rich in vaporized silicates (SiO, SiO2, Na, K, Fe, Mg, TiO)
                // illuminated from below by the molten planetary crust
                r = fmin(1.0, 0.84 * skylight + 0.24);
                g = fmin(1.0, 0.44 * skylight + 0.09);
                b = fmin(1.0, 0.16 * skylight + 0.02);
            }
            else
            {
                const double particulates = p->get_particulates();
                const double Rayleigh = 1.0 - particulates;
                const Color pcol = atmospheric_material_color(p);
                r = fmin(1, (Rayleigh * 0.37 + particulates * pcol.red  ) * skylight);
                g = fmin(1, (Rayleigh * 0.58 + particulates * pcol.green) * skylight);
                b = fmin(1, (Rayleigh * 0.81 + particulates * pcol.blue ) * skylight);
            }

            double redden = 0, sunset_r = 0, sunset_g = 0, sunset_b = 0;
            CelestialObject* sky_source = p->get_light_center();
            const Color sky_light = Color::reflected_daylight(sky_source);
            if (sky_source)
            {
                double atm_high_unused[3], atm_low[3], atm_umbra_unused[3];
                if (p->overcast && p->cloud_map)
                {
                    RGB3 dammit_bots = p->cloud_map->color_at(viewer_lat, viewer_lon);     // why didn't the LLMs use the Color class for this? IT'S EXACTLY WHAT IT'S FKN FOR!
                    atm_low[0] = dammit_bots.r;
                    atm_low[1] = dammit_bots.g;
                    atm_low[2] = dammit_bots.b;
                }
                else atmosphere_colors(p, atm_high_unused, atm_low, atm_umbra_unused);

                double sun_elev = sin(sky_source->Decl_as_radians(here));
                double redden_t = fmin(1.0, fmax(0.0, (0.35 - sun_elev) / (0.35 - 0.02)));
                redden = redden_t * redden_t * (3.0 - 2.0 * redden_t);

                sunset_r = fmin(1, atm_low[0] * skylight);
                sunset_g = fmin(1, atm_low[1] * skylight);
                sunset_b = fmin(1, atm_low[2] * skylight);
            }
            if (!(zoom > 0) || !std::isfinite(zoom) || !(dispcx > 0) || !std::isfinite(altitude)) return;
            const double radius = p->get_equatorial_radius();
            const double dip = radius > 0 ? acos(radius / (radius + fmax(.01, viewer_eye_height))) : 0;
            const double horizon_angle = p->atmospheric_horizon_lift() - dip;
            const bool mapped_horizon = has_mapped_horizon(p);
            if (!mineral)
            {
                r *= sky_light.red; g *= sky_light.green; b *= sky_light.blue;
            }
            sunset_r *= sky_light.red; sunset_g *= sky_light.green; sunset_b *= sky_light.blue;
            const double falloff_r = mineral ? .9985 : .999;
            const double falloff_g = mineral ? .9978 : .9995;
            const double falloff_b = mineral ? .9992 : .9999;
            std::vector<std::array<float, 4>> sky_rows(int(dispcy * 2));
            for (int y = 0; y < dispcy * 2; ++y)
            {
                const double vertical = (dispcy - (y + .5)) / (zoom * dispcx);
                const double up = sin(altitude) + vertical * cos(altitude);
                const double forward = cos(altitude) - vertical * sin(altitude);
                const double elevation = atan2(up, fabs(forward));
                if (!mapped_horizon && elevation < horizon_angle) continue;
                // Fixed angular falloff: zoom selects a smaller region of this same sky.
                const double height = fmax(0.0, elevation - horizon_angle) * dispcx;
                const double row_redden = redden * pow(.99, height);
                const double rr = r * pow(falloff_r, height) * (1 - row_redden) + sunset_r * row_redden;
                const double gg = g * pow(falloff_g, height) * (1 - row_redden) + sunset_g * row_redden;
                const double bb = b * pow(falloff_b, height) * (1 - row_redden) + sunset_b * row_redden;
                const RGB3 color(std::clamp(rr * 255, 0.0, 255.0), std::clamp(gg * 255, 0.0, 255.0),
                    std::clamp(bb * 255, 0.0, 255.0));
                sky_rows[y] = {float(rr * a), float(gg * a), float(bb * a), float(a)};
                sky_grad[y] = RGB3(color.r * a, color.g * a, color.b * a);
            }
            queue_dithered_sky(sky_rows);
        }
    }
}

void draw_cons_lines()
{
    if (!cels[1]) return;
    if (view_mode == vm_system || view_mode == vm_model) return;

    int i, l, m, n;
    ImGuiIO& io = ImGui::GetIO();

    draw_actual_conslines = true;  // here.distance_to(cels[0]->location) < light_year*10;
    bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type) && ((Planet*)cels[whereami])->get_surface_pressure();

    n = constellations.size();
    for (i = 0; i < n; i++)
    {
        if (!constellations[i].vantage_resolved)
        {
            if (constellations[i].vantage_name.size())
            {
                int sidx = find_object(constellations[i].vantage_name.c_str(), true);
                if (sidx < 0)
                {
                    std::cerr << "WARNING: consline.dat vantage " << constellations[i].vantage_name << " does not match a star." << std::endl;
                    constellations[i].vantage.x = constellations[i].vantage.y = constellations[i].vantage.z = nanf("vantage");
                }
                else
                {
                    constellations[i].vantage = cels[sidx]->location;
                }
            }
            else
            {
                constellations[i].vantage = (cels && cels[0]) ? cels[0]->location : Point(0, 0, 0);
            }
            constellations[i].vantage_resolved = true;
        }
    }

    // Determine the single active vantage
    CelestialObject* cur_obj = mycenobj ? mycenobj : (whereami >= 0 && cels ? cels[whereami] : nullptr);
    Star* sys_star = nullptr;
    if (cur_obj)
    {
        if (cur_obj->cenobj && cur_obj->cenobj->typeclass() == class_star)
        {
            sys_star = (Star*)cur_obj->cenobj;
        }
        else if (cur_obj->typeclass() == class_star)
        {
            sys_star = (Star*)cur_obj;
        }
    }

    std::string sys_name = "";
    if (sys_star)
    {
        sys_name = sys_star->name;
        if (sys_name.empty())
        {
            sys_name = ExoConsGenerator::get_consline_star_name(sys_star);
        }
    }
    Point sys_loc = sys_star ? (Point)sys_star->location : here;

    Point active_vantage_pt;
    std::string active_vantage_name = "";
    bool active_vantage_found = false;

    if (sys_star)
    {
        for (i = 0; i < n; i++)
        {
            if (std::isnan(constellations[i].vantage.x))
            {
                continue;
            }
            if (constellations[i].lines.empty() && constellations[i].bounds.empty())
            {
                continue;
            }

            bool matches_name = false;
            if (!constellations[i].vantage_name.empty())
            {
                const std::string& vn = constellations[i].vantage_name;
                if (!sys_name.empty() && vn == sys_name)
                {
                    matches_name = true;
                }
                else if (sys_star->name[0] && vn == sys_star->name)
                {
                    matches_name = true;
                }
                else if (vn == ExoConsGenerator::get_consline_star_name(sys_star))
                {
                    matches_name = true;
                }
            }
            bool is_sun = (sys_star == (cels ? cels[0] : nullptr));
            bool matches_sun = is_sun && is_reference_vantage(constellations[i].vantage_name);
            bool matches_dist = constellations[i].vantage.distance_to(sys_loc) < light_year * 0.1;

            if (matches_name || matches_sun || matches_dist)
            {
                active_vantage_found = true;
                active_vantage_pt = constellations[i].vantage;
                active_vantage_name = constellations[i].vantage_name;
                break;
            }
        }
    }

    if (!active_vantage_found)
    {
        double min_dist = 1e30;
        int best_idx = -1;
        for (i = 0; i < n; i++)
        {
            if (std::isnan(constellations[i].vantage.x))
            {
                continue;
            }
            if (constellations[i].lines.empty() && constellations[i].bounds.empty())
            {
                continue;
            }
            double d = constellations[i].vantage.distance_to(here);
            if (d < min_dist)
            {
                min_dist = d;
                best_idx = i;
            }
        }

        if (best_idx >= 0 && min_dist <= light_year * 10.0)
        {
            active_vantage_found = true;
            active_vantage_pt = constellations[best_idx].vantage;
            active_vantage_name = constellations[best_idx].vantage_name;
        }
    }

    /*if (!active_vantage_found)
    {
        return;
    }*/

    auto belongs_to_active_vantage = [&](const Constellation& c) -> bool
    {
        if (std::isnan(c.vantage.x))
        {
            return false;
        }
        if (!active_vantage_name.empty() && !c.vantage_name.empty())
        {
            if (c.vantage_name == active_vantage_name)
            {
                return true;
            }
        }
        bool active_is_sun = is_reference_vantage(active_vantage_name);
        bool c_is_sun = is_reference_vantage(c.vantage_name);
        if (active_is_sun && c_is_sun)
        {
            return true;
        }
        return c.vantage.distance_to(active_vantage_pt) < light_year * 0.1;
    };

    if (active_vantage_found && active_vantage_pt.distance_to(here) < light_year*10) for (i = 0; i < n; i++)
    {
        if (!belongs_to_active_vantage(constellations[i]))
        {
            continue;
        }

        m = constellations[i].lines.size();
        for (l = 0; l < m; l++)
        {
            if (!constellations[i].lines[l].a || !constellations[i].lines[l].b)
            {
                continue;
            }
            if (constellations[i].lines[l].a == sys_star || constellations[i].lines[l].a == mycenobj)
            {
                continue;
            }
            if (constellations[i].lines[l].b == sys_star || constellations[i].lines[l].b == mycenobj)
            {
                continue;
            }
            if (constellations[i].lines[l].a->deleted)
            {
                continue;
            }
            if (constellations[i].lines[l].b->deleted)
            {
                continue;
            }

            float dx1, dx2, dy1, dy2;

            dx1 = constellations[i].lines[l].a->drawnx;
            dy1 = constellations[i].lines[l].a->drawny;
            if (!projected_position_available(dx1, dy1))
            {
                continue;
            }

            dx2 = constellations[i].lines[l].b->drawnx;
            dy2 = constellations[i].lines[l].b->drawny;
            if (!projected_position_available(dx2, dy2))
            {
                continue;
            }

            wrapped_line(ImVec2(dx1, dy1), ImVec2(dx2, dy2),
                Color::adjust_alpha(global_style.consline_color, 0.21),
                1, io);
        }
    }

    // A label depends on the group's direction, not on any perimeter point's projection.
    n = constellations.size();
    if (show_labels || (show_consln && !draw_actual_conslines))
    {
        for (l = 0; l < n; ++l)
        {
            if (constellations[l].vantage.squared_magnitude()) continue;
            Point direction;
            bool have_direction = false;
            const auto& group = constellations[l];
            const bool prepared = PERF_P108 && !constellation_cache_reference
                && group.bounds.size() <= 4096 && group.lines.size() <= 2048;
            if (prepared)
            {
                auto& record = constellation_label_cache().get(l);
                if (!group.bounds.empty())
                {
                    const auto& points = record.prepare(group.bounds);
                    have_direction = !points.empty();
                    if (!airy_rock) direction = record.boundary_direction();
                    else for (const auto& point : points) direction += refract_true_point(to_viewer_plane(point));
                }
                else
                {
                    direction = record.endpoint_direction(group.lines, Point(here), have_direction);
                    direction = to_viewer_plane(direction, 1);
                }
            }
            else
            {
                if (!constellations[l].bounds.empty())
                {
                    for (const auto &boundary : constellations[l].bounds)
                    {
                        if (!std::isfinite(boundary.RA) || !std::isfinite(boundary.decl)) continue;
                        Point point = to_viewer_plane(Point::from_ra_dec(boundary.RA, boundary.decl, light_year));
                        if (airy_rock) point = refract_true_point(point);
                        direction += point;
                        have_direction = true;
                    }
                }
                else
                {
                    for (const auto &line : constellations[l].lines)
                    {
                        for (Star *star : {line.a, line.b})
                        {
                            if (!star || star->deleted) continue;
                            direction += Point(star->location) - Point(here);
                            have_direction = true;
                        }
                    }
                    direction = to_viewer_plane(direction, 1);
                }
            }
            if (!have_direction || !(direction.squared_magnitude() > 0)) continue;
            if (view_mode == vm_horizon && direction.y < 0) continue;
            const Cartesian2D cart(direction, azimuth + azimuth_correction, altitude, zoom);
            DrawLabel label;
            label.font = global_font;
            label.text = shortnames ? constellations[l].abbrev : constellations[l].name;
            const ImVec2 size = label_size(label);
            label.pos = ImVec2(dispcx + cart.x * dispcx - size.x * .5f,
                dispcy + cart.y * dispcx - size.y * .5f);
            if (!label_on_screen(label.pos, size)) continue;
            label.color = Color::ensure_wcag_contrast(global_style.conslbl_color, whtbkgd, 2.9, 3.5, true);
            #if cache_labels
            labels2draw.push_back(label);
            #else
            ImGui::GetBackgroundDrawList()->AddText(label.font, label.fontsz, label.pos,
                label.color, label.text.c_str());
            #endif
        }
    }

}

void draw_coordinate_axes()
{
    if (!show_axes || !cels[1] || view_mode == vm_system || view_mode == vm_model) return;
    const bool airy_rock = view_mode == vm_horizon && whereami > 0 && uses_rocky_map(cels[whereami]->type)
        && static_cast<Planet*>(cels[whereami])->get_surface_pressure();
    Point axisdir[6] = {xaxis, yaxis, zaxis, center-xaxis, center-yaxis, center-zaxis};
    for (int i = 0; i < 6; ++i)
    {
        Point direction = to_viewer_plane(axisdir[i]);
        if (airy_rock) direction = refract_true_point(direction);
        const Cartesian2D cart(direction, azimuth + azimuth_correction, altitude, zoom);
        DrawLabel label;
        label.font = global_font;
        label.fontsz = 64;
        label.text = (i < 3 ? "+" : "-");
        switch (i % 3)
        {
            case 0: label.text += "X"; label.color = IM_COL32(255, 0, 0, 255); break;
            case 1: label.text += "Y"; label.color = IM_COL32(0, 255, 0, 255); break;
            case 2: label.text += "Z"; label.color = IM_COL32(0, 0, 255, 255); break;
        }
        const ImVec2 size = label_size(label);
        label.pos = ImVec2(dispcx + cart.x * dispcx - size.x * .5f,
            dispcy + cart.y * dispcx - size.y * .5f);
        if (!label_on_screen(label.pos, size)) continue;
        #if cache_labels
        labels2draw.push_back(label);
        #else
        ImGui::GetBackgroundDrawList()->AddText(label.font, label.fontsz, label.pos,
            label.color, label.text.c_str());
        #endif
    }
}

void draw_cached_labels()
{
    for (const DrawLabel& llbl : labels2draw)
    {
        if (!label_on_screen(llbl.pos, label_size(llbl))) continue;
        ImGui::GetBackgroundDrawList()->AddText(llbl.font, llbl.fontsz, llbl.pos, llbl.color, llbl.text.c_str());
    }
    labels2draw.clear();
}

void draw_mouse_cursor(ImGuiIO& io, float scene_offset)
{
    if (!hide_mouse || (frames_without_mousemove > 203) || !cels[1]) return;

    const bool clean_capture = take_snapshot && snapshot_without_interface;
    ImDrawList* draw = clean_capture ? ImGui::GetForegroundDrawList() : ImGui::GetBackgroundDrawList();
    const float mouse_y = io.MousePos.y - (clean_capture ? 0 : scene_offset);
    cursor_size = (int)io.DisplaySize.x/99;
    circle_size = cursor_size / 2.5;

    ImU32 cc[3];
    cc[0] = Color::adjust_alpha(global_style.cursor_color1, 0.18);
    cc[1] = Color::adjust_alpha(global_style.cursor_color2, 0.17);
    cc[2] = Color::adjust_alpha(global_style.cursor_color3, 0.16);

    int i;

    for (i=0; i<3; i++)
    {
        // top
        draw->AddLine(
            ImVec2(io.MousePos.x - circle_size, mouse_y - circle_size*2 + (i-1)*_cursor_fade),
            ImVec2(io.MousePos.x, mouse_y - cursor_size - circle_size + (i-1)*_cursor_fade),
            cc[i], _cursor_fade+1);
        draw->AddLine(
            ImVec2(io.MousePos.x + circle_size, mouse_y - circle_size*2 + (i-1)*_cursor_fade),
            ImVec2(io.MousePos.x, mouse_y - cursor_size - circle_size + (i-1)*_cursor_fade),
            cc[i], _cursor_fade+1);

        // left
        draw->AddLine(
            ImVec2(io.MousePos.x - circle_size*2 + (i-1)*_cursor_fade, mouse_y - circle_size),
            ImVec2(io.MousePos.x - cursor_size - circle_size + (i-1)*_cursor_fade, mouse_y),
            cc[i], _cursor_fade+1);
        draw->AddLine(
            ImVec2(io.MousePos.x - circle_size*2 + (i-1)*_cursor_fade, mouse_y + circle_size),
            ImVec2(io.MousePos.x - cursor_size - circle_size + (i-1)*_cursor_fade, mouse_y),
            cc[i], _cursor_fade+1);

        // bottom
        draw->AddLine(
            ImVec2(io.MousePos.x - circle_size, mouse_y + circle_size*2 - (i-1)*_cursor_fade),
            ImVec2(io.MousePos.x, mouse_y + cursor_size + circle_size - (i-1)*_cursor_fade),
            cc[i], _cursor_fade+1);
        draw->AddLine(
            ImVec2(io.MousePos.x + circle_size, mouse_y + circle_size*2 - (i-1)*_cursor_fade),
            ImVec2(io.MousePos.x, mouse_y + cursor_size + circle_size - (i-1)*_cursor_fade),
            cc[i], _cursor_fade+1);

        // right
        draw->AddLine(
            ImVec2(io.MousePos.x + circle_size*2 - (i-1)*_cursor_fade, mouse_y + circle_size),
            ImVec2(io.MousePos.x + cursor_size + circle_size - (i-1)*_cursor_fade, mouse_y),
            cc[i], _cursor_fade+1);
        draw->AddLine(
            ImVec2(io.MousePos.x + circle_size*2 - (i-1)*_cursor_fade, mouse_y - circle_size),
            ImVec2(io.MousePos.x + cursor_size + circle_size - (i-1)*_cursor_fade, mouse_y),
            cc[i], _cursor_fade+1);
    }
}

static void draw_lavaworld_rock_clouds(Planet *p)
{
    if (!p)
    {
        return;
    }

    double t_cloud = ImGui::GetTime();
    uint32_t cseed = (uint32_t)(whereami >= 0 ? whereami * 1013904223u + 0x7e1a3 : 0x7e1a3);

    const int num_clusters = 22;
    const double sky_R = 400.0;

    struct CloudCluster
    {
        ImVec2 center_screen;
        double radius_px;
        double depth;
        double elev_rad;
        double az_rad;
        uint32_t seed;
        bool valid;
    };

    std::vector<CloudCluster> clusters;
    clusters.reserve(num_clusters);

    double wind_az = t_cloud * 0.006;

    for (int ci = 0; ci < num_clusters; ci++)
    {
        uint32_t chash = cseed + (uint32_t)ci * 2246822519u;
        chash = ((chash >> 16) ^ chash) * 0x45d9f3b;
        chash = ((chash >> 16) ^ chash) * 0x45d9f3b;
        chash = (chash >> 16) ^ chash;

        double u_az = (double)(chash & 0x3FFF) / 16383.0;
        double u_el = (double)((chash >> 14) & 0x1FFF) / 8191.0;
        double u_sz = (double)((chash >> 27) & 0x1F) / 31.0;

        double elev_rad = (12.0 + 56.0 * u_el) * fiftyseventh;
        double az_world = u_az * 2.0 * _pi + wind_az;

        double yw = sky_R * sin(elev_rad);

        double d_az = az_world - azimuth;
        while (d_az > _pi)
        {
            d_az -= 2.0 * _pi;
        }
        while (d_az < -_pi)
        {
            d_az += 2.0 * _pi;
        }

        if (cos(d_az) <= 0.05)
        {
            continue;
        }

        double d_horiz = sky_R * cos(elev_rad);
        double xc = d_horiz * sin(d_az);
        double zc = d_horiz * cos(d_az);
        double yc = yw;

        double yc_rot = yc * cos(altitude) - zc * sin(altitude);
        double zc_rot = yc * sin(altitude) + zc * cos(altitude);

        if (zc_rot <= 1.0)
        {
            continue;
        }

        double sx = (xc / zc_rot) * zoom * dispcx + dispcx;
        double sy = (-yc_rot / zc_rot) * zoom * dispcx + dispcy;

        double cluster_r_m = 65.0 + 75.0 * u_sz;
        double r_px = (cluster_r_m / zc_rot) * zoom * dispcx;

        if (sx + r_px < -120.0 || sx - r_px > dispcx * 2.0 + 120.0 ||
            sy + r_px < -120.0 || sy - r_px > dispcy * 2.0 + 120.0)
        {
            continue;
        }

        CloudCluster cl;
        cl.center_screen = ImVec2((float)sx, (float)sy);
        cl.radius_px = r_px;
        cl.depth = zc_rot;
        cl.elev_rad = elev_rad;
        cl.az_rad = az_world;
        cl.seed = chash;
        cl.valid = true;
        clusters.push_back(cl);
    }

    std::sort(clusters.begin(), clusters.end(), [](const CloudCluster &a, const CloudCluster &b)
    {
        return a.depth > b.depth;
    });

    double is_day = fmin(1.0, luminous_flux * 2.5e-11 + starlight);

    for (const auto &cl : clusters)
    {
        const int num_puffs = 9;
        for (int pi = 0; pi < num_puffs; pi++)
        {
            uint32_t phash = cl.seed + (uint32_t)pi * 1013904223u;
            phash = ((phash >> 16) ^ phash) * 0x45d9f3b;
            phash = ((phash >> 16) ^ phash) * 0x45d9f3b;
            phash = (phash >> 16) ^ phash;

            double puff_ang = (double)(phash & 0x1FFF) / 8191.0 * 2.0 * _pi;
            double puff_dist = (double)((phash >> 13) & 0x1FFF) / 8191.0 * 0.65;
            double puff_scale = 0.55 + 0.45 * ((double)((phash >> 26) & 0x3F) / 63.0);

            float px = cl.center_screen.x + (float)(cos(puff_ang) * puff_dist * cl.radius_px);
            float py = cl.center_screen.y + (float)(sin(puff_ang) * puff_dist * cl.radius_px * 0.75);
            float pr = (float)(cl.radius_px * puff_scale * 0.70);

            // Underside illuminated by glowing molten crust; tops illuminated by sky
            double under_lit = fmax(0.0, sin(puff_ang));
            int cr_under = 245;
            int cg_under = (int)(85 + 45 * under_lit);
            int cb_under = 18;

            int cr_top = (int)(150 + 60 * is_day);
            int cg_top = (int)(95 + 40 * is_day);
            int cb_top = (int)(55 + 25 * is_day);

            int cr = (int)(cr_top * (1.0 - under_lit) + cr_under * under_lit);
            int cg = (int)(cg_top * (1.0 - under_lit) + cg_under * under_lit);
            int cb = (int)(cb_top * (1.0 - under_lit) + cb_under * under_lit);
            int ca = (int)(50 + 35 * under_lit);

            #if lavaworld_rock_cloud_complexity <= 2
            ImU32 puff_col = IM_COL32(cr, cg, cb, ca);
            ImU32 puff_core_col = IM_COL32((int)fmin(255.0, cr * 1.15), (int)fmin(255.0, cg * 1.15), cb, (int)(ca * 1.35));

            ImGui::GetBackgroundDrawList()->AddCircleFilled(ImVec2(px, py), pr, puff_col, 32);
            ImGui::GetBackgroundDrawList()->AddCircleFilled(ImVec2(px, py), pr * 0.55f, puff_core_col, 32);
            #else
            double inv_plex = 1.0 / lavaworld_rock_cloud_complexity;
            ca *= inv_plex;
            for (int pi = 0; pi < lavaworld_rock_cloud_complexity; pi++)
            {
                double ofmax = (double)pi * inv_plex;
                double lpr = pr * (1.0 - 0.44 * ofmax);
                double rgmult = 1.0 + 0.15 * ofmax, amult = 1.0 + 0.35 * ofmax;
                ImU32 puff_col = IM_COL32((int)fmin(255.0, cr * rgmult), (int)fmin(255.0, cg * rgmult), cb, (int)(ca * amult));
                ImGui::GetBackgroundDrawList()->AddCircleFilled(ImVec2(px, py), lpr, puff_col, 32);
            }
            #endif
        }
    }
}

bool draw_cloudy_sky()
{
    #if planetary_rain
    overhead_rain_cover = CloudRainCover();
    overhead_cloud_world = nullptr;
    overhead_cloud_frame = -1;
    #endif
    if (view_mode != vm_horizon)
    {
        return false;
    }

    // See find_horizon(): horizon mode does not imply a world underfoot.
    if (whereami < 0)
    {
        return false;
    }
    CelestialObject *cel = cels[whereami];
    if (!cel)
    {
        return false;
    }
    cel_obj_class cls = cel->typeclass();
    Planet *p = (cls == class_planet || cls == class_moon) ? (Planet*)cel : nullptr;

    if (!p)
    {
        return false;
    }

    const PressureHaze haze = surface_pressure_haze(p);
    draw_pressure_haze_sky(p, haze);
    if (!show_clouds) return false;

    #if lavaworld_rock_clouds
    if (show_terrain)
    {
        if (p && p->type == lavaworld)
        {
            draw_lavaworld_rock_clouds(p);
            return false;
        }
    }
    #endif

    if (!cel->cloud_map || !cel->cloud_map->is_complete())
    {
        return false;
    }
    if (uses_gaseous_map(cel->type))
    {
        return false;
    }

    double planet_radius = cel->get_equatorial_radius();
    if (!(planet_radius > 0) || !std::isfinite(planet_radius))
    {
        planet_radius = cel->volumetric_mean_radius;
    }
    if (!(planet_radius > 0) || !std::isfinite(planet_radius)
        || !(zoom > 0) || !std::isfinite(zoom) || dispcx <= 0 || dispcy <= 0)
    {
        return false;
    }

    // The CPU supplies only camera/lighting constants and a cached refraction
    // curve. Projection, map sampling, cloud geometry, and shading run per pixel.
    constexpr double cloud_height = 5000.0;
    const double eye_height = std::isfinite(viewer_eye_height) ? std::max(0.01, viewer_eye_height) : 1.75;
    const bool mapped_horizon = has_mapped_horizon(cel);
    const double cloud_eye = eye_height + p->exposed_elevation(viewer_lat, viewer_lon);
    const double scale = std::clamp(planet_radius * 0.001, 1200.0, 8000.0);
    const double observer = planet_radius + cloud_eye;
    const double shell = planet_radius + cloud_height;
    const double cos_lat = cos(viewer_lat), sin_lat = sin(viewer_lat);
    const double cos_lon = cos(viewer_lon), sin_lon = sin(viewer_lon);

    // Probe the curve at three altitudes to track atmosphere/temperature edits.
    // Most frames reuse all 1025 samples and the already uploaded GPU texture.
    static Planet *cached_planet = nullptr;
    static double cached_probes[3] = {};
    static float refraction[1025];
    const double probes[3] =
    {
        p->atmospheric_refraction(-half_pi * 0.5),
        p->atmospheric_refraction(0.0),
        p->atmospheric_refraction(half_pi * 0.5)
    };
    bool changed = cached_planet != p;
    for (int i = 0; i < 3; ++i)
    {
        changed = changed || fabs(probes[i] - cached_probes[i]) > 1.0e-7;
    }
    if (changed)
    {
        cached_planet = p;
        for (int i = 0; i < 3; ++i)
        {
            cached_probes[i] = probes[i];
        }
        for (int i = 0; i <= 1024; ++i)
        {
            const double a = -half_pi + i * _pi / 1024.0;
            refraction[i] = (float)(a + p->atmospheric_refraction(a));
        }
    }
    CelestialObject *sun_obj = p->get_light_center();
    const double atm_pressure = observer_pressure(p);
    const double zenith_rad = sun_obj ? find_3D_angle(sun_obj->viewrel, yaxis, center) : 0;
    double atm_yellowing = Color::compute_atmospheric_yellowing(atm_pressure, zenith_rad) * 3;
    if (p->overcast) atm_yellowing = false;
    double high[3], transmitted[3], umbra[3];
    atmosphere_colors(p, high, transmitted, umbra);
    // Use the same atmospheric palette as the sky, independently of the camera angle.
    std::array<double, 3> diffuse = {high[0], high[1], high[2]};
    if (p->overcast)
    {
        const RGB3 deck = cel->cloud_map->color_at(viewer_lat, viewer_lon);
        diffuse = {double(deck.r), double(deck.g), double(deck.b)};
    }
    auto lighting = cloud_illumination(luminous_flux, starlight, p->mean_instellation(),
        atm_pressure, p->get_particulates(), p->overcast,
        {transmitted[0], transmitted[1], transmitted[2]}, diffuse,
        cumulus_day_swing, cumulus_day_exponent, cumulus_day_maximum);
    const Color cloud_light = Color::reflected_daylight(sun_obj);
    lighting.color[0] *= cloud_light.red;
    lighting.color[1] *= cloud_light.green;
    lighting.color[2] *= cloud_light.blue;

    CloudSkyGpuInput in = {};
    in.camera[0] = (float)azimuth;
    in.camera[1] = (float)altitude;
    in.camera[2] = (float)(1.0 / zoom);
    in.camera[3] = (float)(dispcy / (zoom * dispcx));
    // Columns 1..3: planet-fixed east, north, up basis vectors.
    in.camera[4] = (float)-sin_lon;
    in.camera[5] = (float)cos_lon;
    in.camera[8] = (float)(-sin_lat * cos_lon);
    in.camera[9] = (float)(-sin_lat * sin_lon);
    in.camera[10] = (float)cos_lat;
    in.camera[12] = (float)(cos_lat * cos_lon);
    in.camera[13] = (float)(cos_lat * sin_lon);
    in.camera[14] = (float)sin_lat;
    in.world[0] = (float)(observer / scale);
    in.world[1] = (float)(shell / scale);
    in.world[2] = (float)((cloud_height - cloud_eye) * (shell + observer) / (scale * scale));
    // Mapped terrain masks cloud rays when the terrain is painted over the sky.
    const double horizon_dip = acos(std::clamp(planet_radius / (planet_radius + eye_height), 0.0, 1.0));
    in.world[3] = mapped_horizon ? -1.0f : (float)sin(p->atmospheric_horizon_lift() - horizon_dip);
    in.world[8] = 1.0f;
    for (int channel = 0; channel < 3; ++channel)
    {
        in.world[9 + channel] = static_cast<float>(haze.extinction[channel] * scale);
        in.world[12 + channel] = static_cast<float>(haze.light[channel] / 255);
    }
    in.light[0] = (float)lighting.daylight;
    in.light[1] = (float)lighting.body;
    in.light[2] = p->overcast ? 1.0f : 0.0f;
    in.light[3] = 0;

    if (sun_obj && sun_obj->typeclass() == class_star)
    {
        // Warm cloud lighting peaks at the horizon, with a short twilight tail.
        const double sun_elevation = sun_obj->Decl_as_radians(here);
        const double twi_deg = 6.0 * fiftyseventh;
        double twi_mul = 1.0;
        if (sun_elevation < -twi_deg) twi_mul = 0;
        else if (sun_elevation < 0) twi_mul = (sun_elevation + twi_deg) / twi_deg;

        // const double twilight = std::clamp((sun_elevation * fiftyseven + 6.0) / 5.0, 0.0, 1.0);
        // const double low_sun = std::clamp((12.0 - sun_elevation * fiftyseven) / 12.0, 0.0, 1.0);

        in.light[5] = std::clamp( atm_yellowing * 1.5
            // was: (float)(twilight * twilight * (3.0 - 2.0 * twilight) * low_sun * low_sun * (3.0 - 2.0 * low_sun))
            , 0.0, 5.0) * twi_mul;
        // std::cout << "Sunset warmth=" << in.light[5] << endl;
    }
    // Align texture centers with the original CPU map's angular pixel grid.
    in.light[8] = 0.5f / cel->cloud_map->get_width();
    in.light[9] = 0.5f / cel->cloud_map->get_height();
    for (int channel = 0; channel < 3; ++channel) in.light[12 + channel] = (float)lighting.color[channel];
    in.light[15] = 1;
    in.texture = gputex_for(cel->cloud_map);
    in.revision = cel->cloud_map->gen;
    in.refraction = refraction;
    in.sample_overhead = show_terrain && p->has_water >= 0.05 && p->type != lavaworld;
    // Overhead precipitation varies on cloud scales. Reuse the probe within a ten-metre walk.
    in.overhead_reuse_distance = static_cast<float>(10.0 / scale);
    if (horizon_camera_moving(cel) && horizon_quality.limit_motion_detail())
        in.resolution_scale = std::min(.65f, horizon_quality.cloud_scale());
    in.resolve_edges = true;
    if (queue_cloud_sky_gpu(in))
    {
        #if planetary_rain
        overhead_rain_cover = cloud_rain_cover();
        overhead_cloud_lighting = lighting;
        overhead_cloud_world = p;
        overhead_cloud_frame = ImGui::GetFrameCount();
        #endif
        return true;
    }
    return false;
}

#include "debris_catalog.inc"

const DebrisBelt* alienorum::debris_belt(Star& star)
{
    static const auto byHD = []
    {
        std::unordered_map<unsigned, const DebrisBelt*> index;
        for (const auto& belt : debris_catalog) if (belt.hd) index.emplace(belt.hd, &belt);
        return index;
    }();
    static const auto byName = []
    {
        std::unordered_map<std::string, const DebrisBelt*> index;
        for (const auto& belt : debris_catalog) index.emplace(belt.id, &belt);
        index.emplace("Gliese14", index.at("GJ14"));
        index.emplace("Gl14", index.at("GJ14"));
        index.emplace("FomalhautC", index.at("HD216956C"));
        index.emplace("LP876-10", index.at("HD216956C"));
        return index;
    }();
    if (star.multisys && star.get_component() == 'C')
    {
        auto* primary = star.multisys->get_member('A');
        if (star.HD == 216956 || (primary && primary->HD == 216956)) return byName.at("HD216956C");
    }
    if (star.HD)
    {
        auto it = byHD.find(star.HD);
        if (it != byHD.end()) return it->second;
    }
    auto match = [](const char* name) -> const DebrisBelt*
    {
        if (!name || !*name || !strchr("GTHFL", *name)) return nullptr;
        std::string key;
        for (; *name; ++name) if (*name != ' ') key += *name;
        auto it = byName.find(key);
        return it == byName.end() ? nullptr : it->second;
    };
    if (auto* belt = match(star.Gliese)) return belt;
    if (auto* belt = match(star.name)) return belt;
    for (const auto& alias : star.catalog_aliases) if (auto* belt = match(alias.c_str())) return belt;
    return nullptr;
}

void draw_debris_disks()
{
    if (view_mode != vm_spaceship && view_mode != vm_horizon) return;
    const double exposure = view_mode == vm_horizon ? pow(magnbase, sky_mag_shift) : 1.;
    if (exposure < .001 || !(zoom > 0 && dispcx > 0 && dispcy > 0)) return;
    auto camera = [](Point p)
    {
        return rotate3D(rotate3D(to_viewer_plane(p), center, yaxis, -(azimuth + azimuth_correction)),
            center, xaxis, altitude);
    };
    for (auto [index, belt] : frame_debris_disks())
    {
        auto* star = static_cast<Star*>(cels[index]);
        if (star->deleted) continue;
        auto relative = star->location - here;
        Point offset(relative);
        const double radius = AU * belt->radiusAU;
        if (offset.magnitude() > 2 * dispcx * zoom * radius) continue;
        const Point c = camera(offset * (1 / radius));
        // Median resolved FWHM/R and H/R from the sample for censored or absent values.
        double width = belt->widthAU / belt->radiusAU;
        if (belt->widthLimit) width = std::min(width, .727);
        double h = belt->aspect;
        if (!std::isfinite(h)) h = .073;
        if (belt->aspectLimit) h = std::min(h, .073);
        const double s = width / 2.355;
        const double bound = (1 + 3*s) * std::hypot(1., 3*h);
        if (c.z <= -bound) continue;
        // Conservative projection of a bounding sphere, including off-axis views.
        auto bounds = [&](double x, double scale)
        {
            if (c.z <= bound) return std::pair<double,double>{-1, 1};
            double mid = x / c.z;
            double pad = bound * (1 + fabs(mid)) / (c.z - bound);
            return std::pair<double,double>{std::max(-1., scale*(mid-pad)), std::min(1., scale*(mid+pad))};
        };
        const auto [left,right] = bounds(c.x, zoom);
        const auto [bottom,top] = bounds(c.y, zoom*dispcx/dispcy);
        if (left >= right || bottom >= top) continue;

        // Median isotropic inclination conditional on any one-sided constraint.
        double inc = belt->inclination * fiftyseventh;
        if (!std::isfinite(inc)) inc = 60 * fiftyseventh;
        if (belt->inclinationLimit) inc = acos(.5 * (cos(inc) + (belt->inclinationLimit < 0)));
        double pa = std::isfinite(belt->positionAngle) ? belt->positionAngle * fiftyseventh : 0;
        // Keep the same near side as the orbital catalog, which can resolve the
        // 180-degree ambiguity of a projected ellipse (e.g. Beta Pictoris).
        if (star->has_disk)
        {
            inc = star->disk_heliocen_inclination;
            pa = star->disk_heliocen_node;
        }
        const auto plane = system_plane_from_incl_and_node(inc, pa,
            Point::from_ra_dec(star->right_ascension, star->declination, 1, 0));
        const Point pole = camera(rotate3D(Point(0, 1, 0), center, plane.v, -plane.a));
        Color tint = Color::color_from_star(0, star, star->BV_color);
        // Illustrative exposure. Normalize the integrated cross section by belt area,
        // compress the dynamic range and let the shader apply path length and scattering.
        double gain = .09 * pow(belt->dustFraction * 1e4 * belt->solarLuminosity
            * pow(100 / belt->radiusAU, 2) * .25 / s, .35) * exposure;
        gain /= std::max({tint.red, tint.green, tint.blue, 1.e-6});
        DebrisDraw draw;
        draw.zoom = zoom;
        draw.parameters = {float(c.x), float(c.y), float(c.z), float(s),
            float(pole.x), float(pole.y), float(pole.z), float(h),
            float(gain*tint.red), float(gain*tint.green), float(gain*tint.blue), float(dispcy/dispcx),
            float(left), float(bottom), float(right), float(top)};
        queue_debris(draw);
    }
}
