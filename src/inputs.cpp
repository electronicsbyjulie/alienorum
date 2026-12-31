#include "sky_brightness.h"
#include "debris_disks.h"
#include "catalog_lock_trace.h"
#include <random>
#define IMGUI_DEFINE_MATH_OPERATORS

#include "globals.h"
#include "fictionalstars_ui.h"
#include "misc.h"
#include "loaders.h"
#include "housekeeping.h"
#include "inputs.h"
#include "dialogs.h"
#include "imgui_internal.h"
#include "visuals.h"
#include "classes/sscimport.h"
#include "classes/exocons.h"
#include "classes/timesteps.h"
#include "classes/satellite.h"
#include "classes/surfacenavigation.h"
#include "classes/surfacephase.h"
#include "classes/terrainlighting.h"

using namespace alienorum;

namespace
{
    bool pending_default_universe = false;
    bool pending_constellation_reload = false;
    constexpr ImGuiKeyChord imperial_units_shortcut = ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiMod_Shift | ImGuiKey_M;

    void open_asteroid_dialog()
    {
        open_app_dialog(astwnd);
        if (!astorb_loaded.load() && !astorb_loading.load()) start_astorb_background_load();
    }

    void draw_imperial_units_menu_item()
    {
        if (ImGui::MenuItem("Imperial Units", ImGui::GetKeyChordName(imperial_units_shortcut), use_imperial_units))
        {
            process_key_cmd_ctrl_alt_char('M');
            menu_clicked = true;
        }
    }
}

static ViewMode next_surface_map_view(ViewMode mode)
{
    if (mode == vm_sunclock) return vm_bumpmap;
    if (mode == vm_bumpmap) return vm_thermal;
    return vm_sunclock;
}

static const CelestialObject* active_observer()
{
    if (!cels || whereami < 0 || whereami >= ncelobjs || !cels[whereami] || cels[whereami]->deleted) return nullptr;
    return cels[whereami];
}

bool observer_supports_view(ViewMode mode)
{
    const auto* observer = active_observer();
    if (mode == vm_skymap) return observer != nullptr;
    if (mode == vm_system) return observer && mycenobj;
    if (mode != vm_horizon && !is_surface_map_view(mode)) return true;
    if (!observer) return false;
    const auto cls = observer->typeclass();
    return cls == class_planet || cls == class_moon || (is_surface_map_view(mode) && cls == class_star);
}

bool observer_supports_earth_up()
{
    const auto* observer = active_observer();
    return observer && observer->type == artificial;
}

static void enter_surface_map_view(ViewMode mode)
{
    if (!observer_supports_view(mode)) return;

    if (!is_surface_map_view(view_mode))
    {
        zoom = 1;
        altitude = azimuth = 0;
    }
    view_mode = mode;
    viewchanged = true;
    trackidx = -1;
}

static CelestialObject* cloud_refresh_target()
{
    int index = (is_surface_map_view(view_mode) || view_mode == vm_horizon) ? whereami
        : (selected >= 0 ? selected : (trackidx >= 0 ? trackidx : whereami));
    if (index < 0 || index >= ncelobjs || !cels[index]) return nullptr;
    const auto cls = cels[index]->typeclass();
    return cls == class_planet || cls == class_moon ? cels[index] : nullptr;
}


static double velocity_increment(double speed, double fraction)
{
    const double light_frame = speed_of_light / target_frame_rate;
    if (speed > light_frame) return fraction * speed;
    const double physical = fmin(speed * target_frame_rate, std::nextafter(speed_of_light, 0.0));
    const double available = physical < 0.1 * speed_of_light ? speed : light_frame - speed;
    return fraction * available * compute_time_dilation(physical);
}

static void preserve_sublight_velocity(bool was_sublight)
{
    if (was_sublight && velocity.magnitude() * target_frame_rate >= speed_of_light)
    {
        // Leave a rounding margin after normalizing an arbitrarily oriented vector.
        velocity.scale(speed_of_light / target_frame_rate * (1.0 - 1e-14));
    }
}

static void center_object(int index)
{
    if (index >= 0)
    {
        if (view_mode == vm_model)
        {
            view_mode = vm_spaceship;
            set_viewer_location_and_plane();
        }
        if (view_mode == vm_system) view_mode = vm_spaceship;
        const bool surface_map = is_surface_map_view(view_mode);
        double reference = 0;
        if (whereami >= 0)
        {
            if (surface_map) reference = cels[whereami]->timeofday();
            else if (view_mode == vm_skymap) reference = cels[whereami]->equinox_RA;
        }
        azimuth = cels[index]->RA_as_radians(here, reference) * (surface_map ? 1 : -1);
        altitude = cels[index]->Decl_as_radians_refracted(here);
    }
    if (view_mode != vm_skymap || index < 0) enforce_y_pan_limit();
    viewchanged = true;
}

void center_selected()
{
    center_object(selected);
}

void center_tracked()
{
    center_object(trackidx);
}

void enter_model_view()
{
    if (!cels || whereami < 0 || whereami >= ncelobjs || !cels[whereami] || cels[whereami]->deleted) return;
    if (view_mode == vm_model) return;

    view_mode = vm_model;
    trackidx = -1;
    velocity = center;
    spin = 0;
    zoom = 1;
    enforce_y_pan_limit();
    set_viewer_location_and_plane();
    viewchanged = true;
}

static void toggle_tentative_exoplanets()
{
    show_tentative_exoplanets = !show_tentative_exoplanets;
    if (selected >= 0 && !object_passes_exoplanet_filter(cels[selected])) selected = -1;
    if (trackidx >= 0 && !object_passes_exoplanet_filter(cels[trackidx])) trackidx = -1;
    viewchanged = true;
}

int identify_object_under_cursor(ImGuiIO& io, float scene_offset)
{
    const float mouse_y = io.MousePos.y - scene_offset;
    if (view_mode != vm_system && trackidx >= 0 && trackidx == whereami) trackidx = -1;
    int i;
    const auto system_target = [](int index)
    {
        if (index < 0 || cels[index]->type != star) return index;
        return stellar_display_target(static_cast<Star*>(cels[index]))->seqno;
    };

    is_an_obj_under_cursor = -1;
    is_a_locale_under_cursor = nullptr;
    obj_magn_under_cursor = 1e9;
    int threshold = circle_size*1.3;
    bool lsysonly = (view_mode == vm_system);
    const bool selecting = is_click && (lsysonly || !dragged);
    int cursor_source = -1;
    double cursor_distance_squared = 0;
    int cursor_priority = -1;
    bool cursor_disc = false;

    if (trackidx >= 0)
    {
        is_an_obj_under_cursor = system_target(trackidx);
    }
    else for (int index : frame_pick_candidates())
    {
        i = index;
        if (i == whereami && view_mode != vm_system && view_mode != vm_model) continue;
        if (cels[i]->deleted || !object_passes_exoplanet_filter(cels[i])) continue;
        if (view_mode == vm_model && !cels[i]->onscreen) continue;
        if (lsysonly && (cels[i] != mycenobj && cels[i]->cenobj != mycenobj)) continue;
        const auto cls = cels[i]->typeclass();
        const int priority = cls == class_moon ? 3 : cls == class_planet ? 2 : cls == class_star ? 1 : 0;
        if (lsysonly && (!priority || cels[i]->drawnxmin >= cels[i]->drawnxmax)) continue;

        const bool hit_bounds = cels[i]->drawnxmin < cels[i]->drawnxmax
            && io.MousePos.x > cels[i]->drawnxmin && io.MousePos.x < cels[i]->drawnxmax
            && mouse_y > cels[i]->drawnymin && mouse_y < cels[i]->drawnymax;
        bool disc_hit = false;
        if (hit_bounds && priority > 0)
        {
            const double x = (2 * io.MousePos.x - cels[i]->drawnxmin - cels[i]->drawnxmax)
                / (cels[i]->drawnxmax - cels[i]->drawnxmin);
            const double y = (2 * mouse_y - cels[i]->drawnymin - cels[i]->drawnymax)
                / (cels[i]->drawnymax - cels[i]->drawnymin);
            disc_hit = x * x + y * y <= 1;
        }
        if (hit_bounds || (abs(io.MousePos.x - cels[i]->drawnx) < threshold
            && abs(mouse_y - cels[i]->drawny) < threshold))
        {
            // Prioritize by brightness.
            double lmag = vmag_cache[i];

            // Prioritize stars, planets, etc over galaxies.
            if (cels[i]->type == galaxy) lmag += 6;
            else if (cels[i]->label_shown) lmag -= 5;               // Prioritize labeled objects.
            if (std::isnan(lmag)) lmag = INFINITY;

            const double dx = io.MousePos.x - cels[i]->drawnx, dy = mouse_y - cels[i]->drawny;
            const double distance_squared = dx * dx + dy * dy;
            const int target = lsysonly || disc_hit ? i : system_target(i);
            const bool resolved_siblings = cursor_source >= 0 && target != is_an_obj_under_cursor &&
                cels[i]->type == star && cels[cursor_source]->type == star &&
                static_cast<Star*>(cels[i])->multisys &&
                static_cast<Star*>(cels[i])->multisys == static_cast<Star*>(cels[cursor_source])->multisys;
            bool preferred = cursor_source < 0;
            if (lsysonly)
                preferred = priority > cursor_priority ||
                    (priority == cursor_priority && distance_squared < cursor_distance_squared);
            else if (cursor_source >= 0)
            {
                if (disc_hit != cursor_disc) preferred = disc_hit;
                else if (resolved_siblings) preferred = distance_squared < cursor_distance_squared;
                else preferred = lmag < obj_magn_under_cursor ||
                    (lmag == obj_magn_under_cursor && distance_squared < cursor_distance_squared);
            }
            if (preferred)
            {
                is_an_obj_under_cursor = target;
                obj_magn_under_cursor = lmag;
                cursor_source = i;
                cursor_priority = priority;
                cursor_disc = disc_hit;
                cursor_distance_squared = distance_squared;
            }
        }
    }

    if (cursor_source >= 0 && selecting)
    {
        selected = is_an_obj_under_cursor;
        selected_locale = nullptr;
        return selected;
    }

    if (is_an_obj_under_cursor < 0)
    {
        double threshold = 3 / zoom;
        if (is_surface_map_view(view_mode) && whereami >= 0)
        {
            double mlat = lat_from_y(mouse_y - dispcy) * fiftyseven, mlon = lon_from_x(io.MousePos.x - dispcx) * fiftyseven, dlat, dlon, r, br = 1e29;

            if (mlon >  180) mlon -= 360;
            if (mlon < -180) mlon += 360;

            CelestialObject *cel = cels[whereami];
            if (cel->nlocales) for (i=0; i<cel->nlocales; i++)
            {
                dlat = fabs(cel->locales[i].lat - mlat);
                dlon = fabs(std::remainder(cel->locales[i].lon - mlon, 360.0));
                if (dlon < threshold && dlat < threshold)
                {
                    r = sqrt(dlat*dlat + dlon*dlon);
                    if (r < br)
                    {
                        is_a_locale_under_cursor = &cel->locales[i];
                        br = r;
                    }
                }
            }

            if (is_click && !dragged)
            {
                selected_locale = is_a_locale_under_cursor;
                selected = -1;
            }
        }
        else if (selecting)
        {
            selected = -1;
        }
    }
    return -1;
}

bool scene_accepts_mouse(const ImGuiIO& io)
{
    return !menu_clicked && !is_mouse_over_window && !mouse_over_menu && !io.WantCaptureMouse;
}

void SystemViewClicks::update(ImGuiIO& io, float scene_offset)
{
    const bool released = io.MouseReleased[ImGuiMouseButton_Left];
    const bool over_scene = scene_accepts_mouse(io);
    // Scroll rendering can remain in motion after the wheel stops. Only pointer travel
    // since the button press turns a System View release into a drag.
    is_click = released && over_scene
        && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < mouse_drag_threshold * mouse_drag_threshold;
    const int target = over_scene ? identify_object_under_cursor(io, scene_offset) : -1;
    if (released) release(target, io);
}

void SystemViewClicks::release(int target, const ImGuiIO& io)
{
    const double now = ImGui::GetTime();
    const bool pair = target >= 0 && target == previous
        && now - released_at <= io.MouseDoubleClickTime
        && distance(position, io.MousePos) <= io.MouseDoubleClickMaxDist;
    previous = pair ? -1 : target;
    position = io.MousePos;
    released_at = now;
    if (pair)
    {
        selected = target;
        process_key_cmd_char('o');
        if (observer_supports_view(vm_horizon))
        {
            view_mode = vm_horizon;
            set_viewer_location_and_plane();
        }
    }
}

void pan_with_crosshairs(ImGuiIO& io)
{
    if (trackidx >= 0 && view_mode != vm_system) return;
    double& pan_yaw = view_mode == vm_system ? system_view_yaw : azimuth;
    double& pan_pitch = view_mode == vm_system ? system_view_pitch : altitude;
    double amount = 1;
    if (view_mode == vm_skymap) amount = 3;
    else if (is_surface_map_view(view_mode)) amount = 5;
    else if (view_mode == vm_system) amount = -3;
    
    if (view_mode == vm_model) amount *= -1;
    else if (view_mode != vm_system) amount /= zoom;

    if (ImGui::IsMouseDown(2))
    {
        pan_yaw -= 0.01 * amount * fiftyseventh * io.MouseDelta.x;
        pan_pitch += 0.01 * amount * fiftyseventh * io.MouseDelta.y;
        if (view_mode == vm_system) pan_pitch = std::clamp(pan_pitch, -half_pi, half_pi);
        else enforce_y_pan_limit();
        spin = 0;
        viewchanged = true;

        if (view_mode != vm_system && view_mode != vm_model)
        {
            ImVec2 topcen(dispcx, 0), botcen(dispcx, (int)io.DisplaySize.y-1),
                leftcen(0, dispcy), rightcen((int)io.DisplaySize.x-1, dispcy);
            ImGui::GetBackgroundDrawList()->AddLine(topcen, botcen, IM_COL32(0, 0, 255, 128), 1);
            ImGui::GetBackgroundDrawList()->AddLine(leftcen, rightcen, IM_COL32(0, 0, 255, 128), 1);
        }
    }
    else if (ImGui::IsMouseDown(1))
    {
        pan_yaw -= 0.03 * amount * fiftyseventh * io.MouseDelta.x;
        pan_pitch += 0.03 * amount * fiftyseventh * io.MouseDelta.y;
        if (view_mode == vm_system) pan_pitch = std::clamp(pan_pitch, -half_pi, half_pi);
        else enforce_y_pan_limit();
        spin = 0;
        viewchanged = true;

        if (view_mode != vm_system && view_mode != vm_model)
        {
            ImVec2 topcen(dispcx, 0), botcen(dispcx, (int)io.DisplaySize.y-1),
                leftcen(0, dispcy), rightcen((int)io.DisplaySize.x-1, dispcy);
            ImGui::GetBackgroundDrawList()->AddLine(topcen, botcen, IM_COL32(0, 255, 0, 64), 1);
            ImGui::GetBackgroundDrawList()->AddLine(leftcen, rightcen, IM_COL32(0, 255, 0, 64), 1);
        }
    }
    else if (ImGui::IsMouseDown(0))
    {
        pan_yaw -= 0.1 * amount * fiftyseventh * io.MouseDelta.x;
        pan_pitch += 0.1 * amount * fiftyseventh * io.MouseDelta.y;
        if (view_mode == vm_system) pan_pitch = std::clamp(pan_pitch, -half_pi, half_pi);
        else enforce_y_pan_limit();
        spin = 0;
        viewchanged = true;

        if (view_mode != vm_system && view_mode != vm_model)
        {
            ImVec2 topcen(dispcx, 0), botcen(dispcx, (int)io.DisplaySize.y-1),
                leftcen(0, dispcy), rightcen((int)io.DisplaySize.x-1, dispcy);
            ImGui::GetBackgroundDrawList()->AddLine(topcen, botcen, IM_COL32(255, 96, 0, 96), 1);
            ImGui::GetBackgroundDrawList()->AddLine(leftcen, rightcen, IM_COL32(255, 96, 0, 96), 1);
        }
    }
    else
    {
        dragging = false;
        return;
    }

    if (io.MouseDelta.x < 0 && io.MousePos.x < -mouse_drag_threshold*2*io.MouseDelta.x)
    {
        io.MousePos = ImVec2(dispcx*2, io.MousePos.y);
        io.WantSetMousePos = true;
    }
    else if (io.MouseDelta.x > 0 && io.MousePos.x > dispcx*2 - mouse_drag_threshold*2*io.MouseDelta.x)
    {
        io.MousePos = ImVec2(0, io.MousePos.y);
        io.WantSetMousePos = true;
    }

    if (io.MouseDelta.y < 0 && io.MousePos.y < -mouse_drag_threshold*2*io.MouseDelta.y)
    {
        io.MousePos = ImVec2(io.MousePos.x, dispcy*2);
        io.WantSetMousePos = true;
    }
    else if (io.MouseDelta.y > 0 && io.MousePos.y > dispcy*2 - mouse_drag_threshold*2*io.MouseDelta.y)
    {
        io.MousePos = ImVec2(io.MousePos.x, 0);
        io.WantSetMousePos = true;
    }
}

void thread_check_sats()
{
    if (check_sats_thread.joinable())
    {
        check_sats_thread.join();
    }
    check_sats_thread = std::thread(SatSource::check_satcat_and_latest);
}

bool can_find_shore()
{
    if (view_mode != vm_horizon || whereami < 0 || whereami >= ncelobjs || !cels[whereami]
        || cels[whereami]->deleted || generating_fic_texture) return false;
    CelestialObject *object = cels[whereami];
    if (object->typeclass() != class_planet && object->typeclass() != class_moon) return false;
    Planet *planet = static_cast<Planet*>(object);
    return uses_rocky_map(planet->type) && planet->has_water > 0 && planet->surf_map && planet->surf_map->is_complete();
}

bool process_find_shore()
{
    if (!can_find_shore()) return false;
    Planet *planet = static_cast<Planet*>(cels[whereami]);
    double radius = planet->get_equatorial_radius();
    if (!(radius > 0)) radius = planet->volumetric_mean_radius;
    if (!(radius > 0)) radius = earth_radius;
    SurfaceBiomes field(static_cast<uint32_t>(whereami));
    SurfaceSampler surface(planet, planet->surf_map, field, radius, shore_displacement);
    surface.use_measured_shore(viewer_lat, viewer_lon);
    const auto shore = find_nearest_shore(surface, viewer_lat, viewer_lon, azimuth);
    if (!shore.found) return false;
    viewer_lat = shore.latitude;
    viewer_lon = shore.longitude;
    viewer_locale.clear();
    selected_locale = is_a_locale_under_cursor = nullptr;
    velocity = center;
    save_viewer_latlon = false;
    viewchanged = true;
    set_viewer_location_and_plane();
    refresh_star_visibilities();
    return true;
}

static void activate_find_shore()
{
    if (can_find_shore() && !process_find_shore())
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Find Shore", "No shoreline was found on this world.", window);
    }
}

void show_menu()
{
    menu_clicked = false;
    if (ImGui::BeginMainMenuBar())
    {
        menu_ht = static_cast<int>(std::ceil(ImGui::GetWindowHeight()));
        if (ImGui::BeginMenu("File"))
        {
            mouse_over_menu = true;
            if (ImGui::MenuItem("Save Snapshot", "F12")) { process_key_F12(); menu_clicked = true; }
            if (ImGui::MenuItem("Save Snapshot Without Interface", "Shift+F12")) { process_key_shift_F12(); menu_clicked = true; }
            if (ImGui::MenuItem("Save universe files", "U")) { process_key_cmd_char('u'); menu_clicked = true; }
            if (ImGui::MenuItem("Save Scene…", "Ctrl+Shift+S")) { process_key_cmd_ctrl_char('S'); menu_clicked = true; }
            if (ImGui::MenuItem("Open Scene…", "Ctrl+Shift+O")) { process_key_cmd_ctrl_char('O'); menu_clicked = true; }
            if (ImGui::MenuItem("Save Universe As…", "Ctrl+U")) { process_key_cmd_ctrl_char('u'); menu_clicked = true; }
            if (ImGui::MenuItem("Load Default Universe", "F2")) { process_key_F2(); menu_clicked = true; }
            if (ImGui::MenuItem("Load Universe...", "F4")) { process_key_F4(); menu_clicked = true; }
            if (ImGui::MenuItem("Objects in Loaded Universes…", "Shift+F4", loaded_universe_objects_dialog_open()))
            {
                process_key_shift_F4();
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Import SSC Add-On...", "F6")) { process_key_F6(); menu_clicked = true; }
            if (ImGui::MenuItem("Overwrite Map Files On Import", nullptr, &last_ssc_import.overwrite_maps)) menu_clicked = true;
            if (ImGui::MenuItem("Write User Settings", "Shift+U")) { process_key_cmd_char('U'); menu_clicked = true; }

            if (ImGui::MenuItem("Reload Constellations", "F5"))
            {
                pending_constellation_reload = true;
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Save Vantage Constellations", "Shift+F5"))
            {
                process_key_shift_F5();
                menu_clicked = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Object"))
        {
            mouse_over_menu = true;
            if (ImGui::MenuItem("Search...", "F3")) { process_key_F3(); menu_clicked = true; }
            if (ImGui::MenuItem("Track Selected", "T")) { process_key_cmd_char('t'); menu_clicked = true; }
            if (ImGui::MenuItem("Clear Selection", "Shift+S")) { process_key_cmd_char('S'); menu_clicked = true; }
            if (ImGui::MenuItem("Clear Tracking", "Shift+T")) { process_key_cmd_char('T'); menu_clicked = true; }
            int sel = (selected >= 0) ? selected : trackidx;
            const bool has_object = cels && sel >= 0 && sel < ncelobjs && cels[sel] && !cels[sel]->deleted;
            const bool star_selected = has_object && cels[sel]->typeclass() == class_star;
            if (ImGui::MenuItem("Add to Favorite Stars", "Ctrl+D", false, star_selected))
            {
                process_key_cmd_ctrl_char('d');
                menu_clicked = true;
            }
            ImGui::Separator();
            bool rise_alert_active = (has_object && cels[sel]->alert_rise);
            bool set_alert_active = (has_object && cels[sel]->alert_set);
            if (ImGui::MenuItem("Alert on Rise", "[", rise_alert_active, has_object))
            {
                process_key_cmd_char('[');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Alert on Set", "]", set_alert_active, has_object))
            {
                process_key_cmd_char(']');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Play Rise/Set Sounds", nullptr, &play_rise_set_sound))
            {
                save_user_json();
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Select Rise Sound...", nullptr))
            {
                process_select_rise_sound();
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Select Set Sound...", nullptr))
            {
                process_select_set_sound();
                menu_clicked = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Populate Region...", "Ctrl+P")) { open_fictional_region(); menu_clicked = true; }
            if (ImGui::MenuItem("Add Object...", "Shift+A")) { process_key_cmd_char('A'); menu_clicked = true; }
            if (ImGui::MenuItem("Add Satellite...", "^")) { process_key_cmd_char('^'); menu_clicked = true; }
            if (ImGui::MenuItem("Add Asteroid...", ".")) { open_asteroid_dialog(); menu_clicked = true; }
            if (ImGui::MenuItem("Add Comet...", ";")) { open_app_dialog(cometwnd); menu_clicked = true; }
            if (ImGui::MenuItem("Edit Object...", "Shift+E")) { process_key_cmd_char('E'); menu_clicked = true; }
            if (ImGui::MenuItem("Delete Object", "Del", false, has_object && sel > 0 && cels[sel]->user_added))
            {
                process_key_delete();
                menu_clicked = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Spacetime"))
        {
            mouse_over_menu = true;
            if (ImGui::MenuItem("Go to Object", "O")) { process_key_cmd_char('o'); menu_clicked = true; }
            if (ImGui::MenuItem("Go and Use Local Timesteps", "Ctrl+O")) { process_key_cmd_ctrl_char('o'); menu_clicked = true; }
            if (ImGui::MenuItem("Return Home", "R")) { process_key_cmd_char('r'); menu_clicked = true; }
            if (ImGui::MenuItem("Find Shore", "Ctrl+F", false, can_find_shore()))
            {
                activate_find_shore();
                menu_clicked = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Spaceflight/Speed Up", "+")) { process_key_cmd_char('+'); menu_clicked = true; }
            if (ImGui::MenuItem("Slow Down", "-")) { process_key_cmd_char('-'); menu_clicked = true; }
            if (ImGui::MenuItem("Steer Left", "Left Arrow")) { process_key_arrowleft(); menu_clicked = true; }
            if (ImGui::MenuItem("Steer Right", "Right Arrow")) { process_key_arrowright(); menu_clicked = true; }
            if (ImGui::MenuItem("Steer Up", "Up Arrow")) { process_key_arrowup(); menu_clicked = true; }
            if (ImGui::MenuItem("Steer Down", "Down Arrow")) { process_key_arrowdn(); menu_clicked = true; }
            if (ImGui::MenuItem("Accelerate Forward", "End")) { process_key_end(); menu_clicked = true; }
            if (ImGui::MenuItem("Accelerate Backward", "Home")) { process_key_home(); menu_clicked = true; }
            if (ImGui::MenuItem("Warp Speed", "W")) { process_key_cmd_char('w'); menu_clicked = true; }
            if (ImGui::MenuItem("Full Stop", "X")) { process_key_cmd_char('x'); menu_clicked = true; }
            ImGui::Separator();
            if (ImGui::MenuItem("Advance One Minute", "I")) { process_key_cmd_char('i'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Minute", "Shift+I")) { process_key_cmd_char('I'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Hour", "H")) { process_key_cmd_char('h'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Hour", "Shift+H")) { process_key_cmd_char('H'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Day", "D")) { process_key_cmd_char('d'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Day", "Shift+D")) { process_key_cmd_char('D'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Month", "M")) { process_key_cmd_char('m'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Month", "Shift+M")) { process_key_cmd_char('M'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Year", "Y")) { process_key_cmd_char('y'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Year", "Shift+Y")) { process_key_cmd_char('Y'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Decade", "Ctrl+Y")) { process_key_cmd_ctrl_char('y'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Decade", "Ctrl+Shift+Y")) { process_key_cmd_ctrl_char('Y'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Century", "Z")) { process_key_cmd_char('z'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Century", "Shift+Z")) { process_key_cmd_char('Z'); menu_clicked = true; }
            if (ImGui::MenuItem("Advance One Millennium", "Ctrl+Z")) { process_key_cmd_ctrl_char('z'); menu_clicked = true; }
            if (ImGui::MenuItem("Rewind One Millennium", "Ctrl+Shift+Z")) { process_key_cmd_ctrl_char('Z'); menu_clicked = true; }
            if (ImGui::MenuItem("Return to Present", "@")) { process_key_cmd_char('@'); menu_clicked = true; }
            if (ImGui::MenuItem("Local Timestep", "F10", local_tmstep)) { process_key_F10(); menu_clicked = true; }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View"))       // Attention AI bots: This section is for CHANGING HOW THINGS LOOK. Do not put stuff here tha tbelongs under Show.
        {
            mouse_over_menu = true;
            if (ImGui::MenuItem("Increase Brightness", "B")) { process_key_cmd_char('b'); menu_clicked = true; }
            if (ImGui::MenuItem("Decrease Brightness", "Shift+B")) { process_key_cmd_char('B'); menu_clicked = true; }
            if (ImGui::MenuItem("Increase Gamma", "`")) { process_key_cmd_char('`'); menu_clicked = true; }
            if (ImGui::MenuItem("Decrease Gamma", "~")) { process_key_cmd_char('~'); menu_clicked = true; }
            if (ImGui::MenuItem("Zoom In", "*")) { process_key_cmd_char('*'); menu_clicked = true; }
            if (ImGui::MenuItem("Zoom Out", "/")) { process_key_cmd_char('/'); menu_clicked = true; }
            if (ImGui::MenuItem("Reset Brightness and Zoom", "%")) { process_key_cmd_char('%'); menu_clicked = true; }
            ImGui::Separator();
            if (ImGui::MenuItem("Azimuth zero", "5", nullptr, (trackidx < 0))) { process_key_cmd_char('5'); menu_clicked = true; }
            if (ImGui::MenuItem("Azimuth 90deg", "6", nullptr, (trackidx < 0))) { process_key_cmd_char('6'); menu_clicked = true; }
            if (ImGui::MenuItem("Azimuth 180deg", "8", nullptr, (trackidx < 0))) { process_key_cmd_char('8'); menu_clicked = true; }
            if (ImGui::MenuItem("Azimuth 270deg", "4", nullptr, (trackidx < 0))) { process_key_cmd_char('4'); menu_clicked = true; }
            ImGui::Separator();
            if (ImGui::MenuItem("Regenerate Clouds", "Ctrl+Shift+C", false, cloud_refresh_target() != nullptr))
            {
                process_key_cmd_ctrl_char('C');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Red Light Mode", "Shift+R", redlight_mode)) { process_key_cmd_char('R'); menu_clicked = true; }
            if (ImGui::MenuItem("White Background Mode", "Shift+W", whtbkgd)) { process_key_cmd_char('W'); menu_clicked = true; }
            if (ImGui::MenuItem("Fullscreen", "F11", fullscreen)) { process_key_F11(); menu_clicked = true; }
            ImGui::Separator();
            if (ImGui::MenuItem(vmtext[0], "&", view_mode == vm_spaceship)) { process_key_cmd_char('&'); menu_clicked = true; }
            if (ImGui::MenuItem(vmtext[1], "_", view_mode == vm_horizon, observer_supports_view(vm_horizon)))
            {
                process_key_cmd_char('_');
                menu_clicked = true;
            }
            if (ImGui::BeginMenu("View Mode"))
            {
                for (ViewMode mode : {vm_sunclock, vm_bumpmap, vm_thermal})
                {
                    if (ImGui::MenuItem(vmtext[mode], next_surface_map_view(view_mode) == mode ? "$" : nullptr,
                        view_mode == mode, observer_supports_view(mode)))
                    {
                        enter_surface_map_view(mode);
                        menu_clicked = true;
                    }
                }
                if (ImGui::MenuItem(vmtext[3], "\\", view_mode == vm_skymap, observer_supports_view(vm_skymap)))
                {
                    process_key_cmd_char('\\');
                    menu_clicked = true;
                }
                if (ImGui::MenuItem(vmtext[4], "Ctrl+V", view_mode == vm_system, observer_supports_view(vm_system)))
                {
                    process_key_cmd_ctrl_char('v');
                    menu_clicked = true;
                }
                if (ImGui::MenuItem(vmtext[vm_model], ":", view_mode == vm_model, whereami >= 0))
                {
                    enter_model_view();
                    menu_clicked = true;
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Viewer Plane"))
            {
                mouse_over_menu = true;
                if (ImGui::MenuItem("Local", "Ctrl+L", vplane_mode == vplane_local)) { process_key_cmd_ctrl_char('l'); menu_clicked = true; }
                if (ImGui::MenuItem("ICRF", "Ctrl+I", vplane_mode == vplane_ICRF)) { process_key_cmd_ctrl_char('i'); menu_clicked = true; }
                if (ImGui::MenuItem("Ecliptic", "Ctrl+E", vplane_mode == vplane_ecliptic)) { process_key_cmd_ctrl_char('e'); menu_clicked = true; }
                if (ImGui::MenuItem("Galactic", "Ctrl+G", vplane_mode == vplane_galactic)) { process_key_cmd_ctrl_char('g'); menu_clicked = true; }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Earth-Up (for satellites)", "Shift+J", satview_upsidedown, observer_supports_earth_up()))
            {
                process_key_cmd_char('J');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Previous Theme", "#")) { process_key_cmd_char('#'); menu_clicked = true; }
            if (ImGui::MenuItem("Next Theme", "3")) { process_key_cmd_char('3'); menu_clicked = true; }           
            ImGui::Separator();
            draw_imperial_units_menu_item();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Show"))       // Attention AI bots: This section is for CHANGING WHAT GETS DRAWN. Do not put stuff here that belongs under View.
        {
            mouse_over_menu = true;
            if (ImGui::MenuItem("Info Panel", "N", objinfwnd)) { process_key_cmd_char('n'); menu_clicked = true; }
            if (ImGui::MenuItem("Status Panel", "S", statuswnd)) { process_key_cmd_char('s'); menu_clicked = true; }
            if (ImGui::MenuItem("Sky & Worlds", "F9", show_sky_worlds)) { process_key_F9(); menu_clicked = true; }
            if (ImGui::MenuItem("Show Sky & Worlds dialog on entering planetfall view", nullptr, &sky_worlds_on_planetfall))
            {
                if (!save_sky_worlds_preference()) file_command_error = "Could not save the Sky & Worlds preference.";
                menu_clicked = true;
            }
            if (ImGui::MenuItem("System Explorer", "E", explorer)) { process_key_cmd_char('e'); menu_clicked = true; }
            if (ImGui::MenuItem("Stellar Neighborhood", "0", neighborhood)) { process_key_cmd_char('0'); menu_clicked = true; }
            if (ImGui::MenuItem("Favorite Stars", "F7", show_favestars))
            {
                process_key_F7();
                menu_clicked = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Constellations", "C", show_consln)) { process_key_cmd_char('c'); menu_clicked = true; }
            if (ImGui::MenuItem("RA/Dec Grid", "G", show_grid)) { process_key_cmd_char('g'); menu_clicked = true; }
            if (ImGui::MenuItem("Star Labels", "L", show_labels)) { process_key_cmd_char('l'); menu_clicked = true; }
            if (ImGui::BeginMenu("Label Stars By"))
            {
                mouse_over_menu = true;
                if (ImGui::MenuItem("Brightest Stars", "A", cbolbls_selected_idx == lbltype_brightest)) { process_key_cmd_char('a'); menu_clicked = true; }
                if (ImGui::MenuItem("Intrinsically Brightest", "V", cbolbls_selected_idx == lbltype_intrinsic)) { process_key_cmd_char('v'); menu_clicked = true; }
                if (ImGui::MenuItem("Nearest Stars", "Shift+N", cbolbls_selected_idx == lbltype_nearby)) { process_key_cmd_char('N'); menu_clicked = true; }
                if (ImGui::MenuItem("Bayer Designations", "Shift+F", cbolbls_selected_idx == lbltype_Bayer)) { process_key_cmd_char('F'); menu_clicked = true; }
                if (ImGui::MenuItem("Flamsteed Numbers", "F", cbolbls_selected_idx == lbltype_Flamsteed)) { process_key_cmd_char('f'); menu_clicked = true; }
                if (ImGui::MenuItem("Gould Uranometria Numbers", "Shift+G", cbolbls_selected_idx == lbltype_Gould)) { process_key_cmd_char('G'); menu_clicked = true; }
                if (ImGui::MenuItem("Sunlike Stars", "Shift+C", cbolbls_selected_idx == lbltype_sunlike)) { process_key_cmd_char('C'); menu_clicked = true; }
                if (ImGui::MenuItem("Stars with Planets", "Shift+P", cbolbls_selected_idx == lbltype_planets)) { process_key_cmd_char('P'); menu_clicked = true; }
                if (ImGui::MenuItem("Stars with Planets in HZ", "Shift+L", cbolbls_selected_idx == lbltype_planethz)) { process_key_cmd_char('L'); menu_clicked = true; }
                if (ImGui::MenuItem("Stars with Known Poles", "Shift+X", cbolbls_selected_idx == lbltype_knpole)) { process_key_cmd_char('X'); menu_clicked = true; }
                if (ImGui::MenuItem("Binary Systems", "2", cbolbls_selected_idx == lbltype_binary)) { process_key_cmd_char('2'); menu_clicked = true; }

                if (cbolbls_selected_idx == lbltype_brightest
                    || cbolbls_selected_idx == lbltype_intrinsic
                    || cbolbls_selected_idx == lbltype_nearby
                    || cbolbls_selected_idx == lbltype_planets
                    )
                {
                    if (ImGui::MenuItem("Tighten Threshold", ">")) { process_key_cmd_char('>'); menu_clicked = true; }
                    if (ImGui::MenuItem("Loosen Threshold", "<")) { process_key_cmd_char('<'); menu_clicked = true; }
                }

                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Short Labels", "Ctrl+S", shortnames)) { process_key_cmd_ctrl_char('s'); menu_clicked = true; }
            if (ImGui::MenuItem("Favorite Star Labels", "Ctrl+Shift+D", label_favestars))
            {
                process_key_cmd_ctrl_char('D');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Galaxy Labels", "K", label_galaxies)) { process_key_cmd_char('k'); menu_clicked = true; }
            if (ImGui::MenuItem("Galaxy Band", "Shift+K", show_galaxy_band)) { process_key_cmd_char('K'); menu_clicked = true; }
            if (ImGui::MenuItem("Dust and Debris Disks", "Ctrl+J", show_debris_disks))
            {
                process_key_cmd_ctrl_char('j');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Satellites", "J", show_sats)) { process_key_cmd_char('j'); menu_clicked = true; }
            if (ImGui::MenuItem("Unconfirmed and Controversial Planets", "F8", show_tentative_exoplanets))
            {
                toggle_tentative_exoplanets();
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Local System Objects", "Shift+V", show_localsys)) { process_key_cmd_char('V'); menu_clicked = true; }
            if (ImGui::MenuItem("Local System Labels", "P", lbl_localsys)) { process_key_cmd_char('p'); menu_clicked = true; }
            if (ImGui::MenuItem("Orbits", "Shift+O", show_orbits)) { process_key_cmd_char('O'); menu_clicked = true; }
            if (ImGui::MenuItem("Coordinate Axes", "|", show_axes)) { process_key_cmd_char('|'); menu_clicked = true; }
            ImGui::Separator();
            if (ImGui::MenuItem("Realism Mode (no annotations)", "!")) { process_key_cmd_char('!'); menu_clicked = true; }
            if (ImGui::MenuItem("Default Annotations", "1")) { process_key_cmd_char('1'); menu_clicked = true; }
            if (ImGui::MenuItem("Terrain", "Ctrl+T", show_terrain))
            {
                process_key_cmd_ctrl_char('t');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Dynamically Update Surface Ice", "Ctrl+Shift+I", dynamic_surface_ice))
            {
                process_key_cmd_ctrl_char('I');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Clouds", "Ctrl+C", show_clouds))
            {
                process_key_cmd_ctrl_char('c');
                menu_clicked = true;
            }
            if (ImGui::MenuItem("Hide Mouse Cursor", ",")) { process_key_cmd_char(','); menu_clicked = true; }
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
        if (ImGui::IsItemHovered()) mouse_over_menu = true;                 // Yet another ImgUI feature that doesn't work.
    }
}

double daystep = 1, hourstep = 1.0/24, monthstep = 30, yearstep = oneyear/oneday;
void step_simulation_time(double days, bool preserve_solar_time)
{
    if (!std::isfinite(days) || !std::isfinite(JDnow)) return;
    const double original = JDnow;
    CelestialObject *reference = nullptr;
    if (local_tmstep && whereami >= 0 && whereami < ncelobjs) reference = cels[whereami];
    else
    {
        for (int i = 0; i < ncelobjs; ++i)
        {
            if (cels[i] && !cels[i]->deleted && cels[i]->typeclass() == class_planet && !strcmp(cels[i]->name, "Earth"))
            {
                reference = cels[i];
                break;
            }
        }
    }
    std::vector<CelestialObject*> ancestors;
    for (CelestialObject *object = reference; object; object = object->orbit ? object->orbit->center : nullptr)
    {
        if (std::find(ancestors.begin(), ancestors.end(), object) != ancestors.end())
        {
            ancestors.clear();
            reference = nullptr;
            break;
        }
        ancestors.push_back(object);
    }
    const auto set_epoch = [&](double epoch)
    {
        simnow = (epoch - J2000) * oneday + J2000_TIME_T;
        for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it)
        {
            switch ((*it)->typeclass())
            {
                case class_star: static_cast<Star*>(*it)->update_location(simnow); break;
                case class_planet: static_cast<Planet*>(*it)->update_location(simnow); break;
                case class_moon: static_cast<Moon*>(*it)->update_location(simnow); break;
                case class_comet: static_cast<Comet*>(*it)->update_location(simnow); break;
                case class_satellite: static_cast<Satellite*>(*it)->update_location(simnow); break;
                default: break;
            }
        }
    };
    double target = original + days;
    if (preserve_solar_time && reference && reference->get_light_center() != reference)
    {
        const double period = fabs(reference->stellar_day()) / oneday;
        const auto phase = [&](double epoch)
        {
            set_epoch(epoch);
            return reference->local_solar_time(0);
        };
        target = solar_time_preserving_step(original, days, period, phase);
    }
    JDnow = target;
    set_epoch(target);
    if (target != original) surface_phase_clock.fetch_add(1, std::memory_order_release);
    viewchanged = true;
    if (fabs(days) >= 365) redo_proper_motions = true;
    compute_object_draw_coordinates();
}

void find_time_steps()
{
    daystep = 1;
    hourstep = 1.0/24;
    monthstep = 30;
    yearstep = oneyear/oneday;
    if (local_tmstep && whereami >= 0 && whereami < ncelobjs && cels[whereami])
    {
        CelestialObject *cel = cels[whereami];
        daystep = cel->stellar_day() / oneday;
        if (!std::isfinite(daystep) || daystep <= 0) daystep = 1;
        hourstep = daystep / 24;
        if (cel->orbit && std::isfinite(cel->orbit->period) && cel->orbit->period > 0) yearstep = cel->orbit->period / oneday;
        monthstep = yearstep / 12;
        if (monthstep >= daystep*2) monthstep = daystep * floor(monthstep / daystep);
        if (yearstep >= daystep*2) yearstep = daystep * floor(yearstep / daystep);
    }
}

void process_key_cmd_char(char c)
{
    ImGuiIO &io = ImGui::GetIO();
    if (io.KeyCtrl) return;

    cel_obj_class cls;
    if (!cels[1]) return;

    // Keep this line to uncomment when testing which keystrokes ImGui recognizes.
    // std::cout << c << std::endl;

    // IMPORTANT: Any keyboard shortcuts added here should also be added to show_menu().
    //
    // The dev dial shortcuts 'q' and 'Q' are deliberately absent from the menu.

    find_time_steps();

    switch (c)
    {
        case 'a': cbolbls_selected_idx = lbltype_brightest; show_labels = true; break;

        case 'A':
        if (explorer && celidx_sel_in_sysxplor >= 0) addcenidx = celidx_sel_in_sysxplor;
        else if (selected >= 0) addcenidx = selected;
        else if (trackidx >= 0) addcenidx = trackidx;
        else if (whereami >= 0) addcenidx = whereami;
        if (addcenidx < 0) return;
        cboceltyp_selected_idx = 2;
        cls = cels[addcenidx]->typeclass();
        if (cls == class_planet) cboceltyp_selected_idx = 6;
        else if (cls == class_moon) cboceltyp_selected_idx = 7;
        open_app_dialog(addcelwnd);
        break;

        case 'b': sky_brightness *= 1.1; global_brightness *= 1.1; viewchanged = true; break;
        case 'B': sky_brightness *= 0.9; global_brightness *= 0.9; viewchanged = true; break;
        case 'c': show_consln = !show_consln; break;
        case 'C': cbolbls_selected_idx = lbltype_sunlike; show_labels = true; break;
        case 'd': step_simulation_time(daystep); break;
        case 'D': step_simulation_time(-daystep); break;

        case 'e':
        toggle_app_dialog(explorer);
        break;

        case 'E':
        if (selected >= 0) editidx = selected;
        else if (trackidx >= 0) editidx = trackidx;
        else if (whereami >= 0) editidx = whereami;
        if (!objedtwnd) reset_closed_object_editor();
        if (editidx >= 0)
        {
            open_app_dialog(objedtwnd);
            CelestialObject *cel = cels[editidx];
            if (cel->type == star) cbo_edt_units = 1;
            else if (uses_gaseous_map(cel->type)) cbo_edt_units = 2;
            else if (uses_rocky_map(cel->type)) cbo_edt_units = 3;
            else cbo_edt_units = 0;
        }
        else objedtwnd = false;
        break;

        case 'f': cbolbls_selected_idx = lbltype_Flamsteed; show_labels = true; break;
        case 'F': cbolbls_selected_idx = lbltype_Bayer; show_labels = true; break;

        case 'g': show_grid = !show_grid; break;
        case 'G': cbolbls_selected_idx = lbltype_Gould; show_labels = true; break;
        case 'h': step_simulation_time(hourstep, false); break;
        case 'H': step_simulation_time(-hourstep, false); break;
        case 'i': step_simulation_time(1.0/1440, false); break;
        case 'I': step_simulation_time(-1.0/1440, false); break;
        case 'j': show_sats = !show_sats; break;
        case 'J': if (observer_supports_earth_up()) satview_upsidedown = !satview_upsidedown; break;
        case 'k': label_galaxies = !label_galaxies; break;
        case 'K': show_galaxy_band = !show_galaxy_band; break;
        case 'l': show_labels = !show_labels; break;
        case 'L': cbolbls_selected_idx = lbltype_planethz; show_labels = true; break;
        case 'm': step_simulation_time(monthstep); break;
        case 'M': step_simulation_time(-monthstep); break;
        case 'n': toggle_app_dialog(objinfwnd); break;
        case 'N': cbolbls_selected_idx = lbltype_nearby; show_labels = true; break;

        case 'o':
        if (view_mode == vm_system) view_mode = vm_spaceship;
        if (selected < 0 && trackidx >= 0) selected = trackidx;
        if (selected >= 0)
        {
            go_to_celestial_object(selected);
            if (whereami >= 0 && cels[whereami] == cels[whereami]->cenobj) cbolbls_selected_idx = lbltype_brightest;
            set_viewer_location_and_plane();
            selected = trackidx = -1;
            sky_brightness = global_brightness = default_brightness;
            viewer_locale = "";
            zoom = global_brightness = 1;
        }
        else if (selected_locale)
        {
            viewer_lat = selected_locale->lat * fiftyseventh;
            viewer_lon = selected_locale->lon * fiftyseventh;
            viewer_tz  = selected_locale->tz;
            viewer_dst = selected_locale->dst_rule;
            viewer_locale = selected_locale->name;
            view_mode = vm_horizon;
            show_localsys = true;
        }
        else break;

        if (view_mode == vm_skymap || is_surface_map_view(view_mode)) altitude = 0;
        if (view_mode == vm_system) view_mode = vm_spaceship;
        velocity = center;
        viewchanged = true;
        refresh_star_visibilities();
        break;

        case 'O': show_orbits = !show_orbits; break;
        case 'p': lbl_localsys = !lbl_localsys; break;
        case 'P': cbolbls_selected_idx = lbltype_planets; show_labels = true; break;
        case 'q': dev_dial *= (1.0 + dev_dial_step); viewchanged=true; break;
        case 'Q': dev_dial *= (1.0 - dev_dial_step); viewchanged=true; break;

        case 'r':
        velocity = center;
        whtbkgd = false;
        zoom = 1;
        spin = 0;
        go_to_celestial_object(iamhome);
        trackidx = -1;
        view_mode = vm_spaceship;
        vplane_mode = vplane_local;
        viewer_lat = viewer_home_lat;
        viewer_lon = viewer_home_lon;
        viewer_tz  = viewer_home_tz;
        viewer_dst = viewer_home_dst;
        viewer_locale = "";
        save_viewer_latlon = true;
        set_viewer_location_and_plane();
        sky_brightness = global_brightness = default_brightness;
        global_gamma = viewer_gamma;
        neighb_rthresh = 25 * light_year;
        show_consln = show_grid = show_labels = lbl_localsys = show_localsys = show_sats = statuswnd = objinfwnd = label_galaxies = show_galaxy_band = show_debris_disks = true;
        show_orbits = shortnames = false;
        cbolbls_selected_idx = lbltype_brightest;
        appmagn_lblcut = 2.5;
        absmagn_lblcut = -3.5;
        distance_lblcut = 25*light_year;
        planets_lblcut = 1;
        [[fallthrough]];
        case '@':
        redo_proper_motions = viewchanged = true;
        simnow = std::time(nullptr);
        JDnow = ((double)simnow - J2000_TIME_T)/oneday + J2000;
        compute_object_draw_coordinates();
        break;

        case 'R': redlight_mode = !redlight_mode; apply_default_style(); break;
        case 's': toggle_app_dialog(statuswnd); break;
        case 'S': selected = -1; if (view_mode == vm_system) view_mode = vm_spaceship; break;

        case 't':
        if (trackidx >= 0)
        {
            selected = trackidx;
            trackidx = -1;
            center_selected();
        }
        else
        {
            center_selected();
            trackidx = selected;
            selected = -1;
        }
        if (view_mode == vm_system) view_mode = vm_spaceship; 
        viewchanged = true;
        break;

        case 'T': trackidx = -1; break;
        case 'u':
        if (view_mode == vm_horizon)
        {
            static std::mt19937 view_random{std::random_device{}()};
            view_mode = std::bernoulli_distribution(0.5)(view_random) ? vm_system : vm_spaceship;
            viewchanged = true;
        }
        save_universe(true);
        break;

        case 'U':
        save_viewer_latlon = true;
        save_user_json();
        break;

        case 'v': cbolbls_selected_idx = lbltype_intrinsic; show_labels = true; break;
        case 'V': show_localsys = !show_localsys; viewchanged = true; break;

        case 'w':
        {
            const bool leaving_model = view_mode == vm_model;
            view_mode = vm_spaceship;
            if (leaving_model) set_viewer_location_and_plane();
            if (velocity.magnitude())
            {
                velocity.scale(speed_of_light * 1.00001 / target_frame_rate);
            }
            else
            {
                velocity.x =  sin(azimuth+azimuth_correction) * cos(altitude) * speed_of_light * 1.00001 / target_frame_rate;
                velocity.z =  cos(azimuth+azimuth_correction) * cos(altitude) * speed_of_light * 1.00001 / target_frame_rate;
                velocity.y =  sin(altitude) * speed_of_light * 1.00001 / target_frame_rate;
                velocity = to_viewer_plane(velocity, -1);
            }
            spin = 0;
            viewchanged = true;
            took_off_from = whereami;
            tookoff_countdown = 5;
            whereami = -1;
            viewer_locale = "";
            break;
        }

        case 'W': whtbkgd = !whtbkgd; break;

        case 'x':
        velocity = center;
        viewchanged = true;
        break;
        case 'X': cbolbls_selected_idx = lbltype_knpole; show_labels = true; break;

        case 'y': redo_proper_motions = true; step_simulation_time(yearstep); break;
        case 'Y': redo_proper_motions = true; step_simulation_time(-yearstep); break;
        case 'z': redo_proper_motions = true; step_simulation_time(yearstep*100); break;
        case 'Z': redo_proper_motions = true; step_simulation_time(-yearstep*100); break;

        case '0': toggle_app_dialog(neighborhood); break;

        case '1':
        show_consln = show_grid = show_labels = label_favestars = label_galaxies = true;
        show_localsys = lbl_localsys = statuswnd = objinfwnd = (view_mode != vm_skymap);
        if (cbolbls_selected_idx == lbltype_brightest) appmagn_lblcut = (view_mode == vm_skymap) ? 2.1 : 2.5;
        break;

        case '2': cbolbls_selected_idx = lbltype_binary; show_labels = true; break;

        case '3':
        themes_selected_idx++;
        if ((unsigned)themes_selected_idx >= themes.size()) themes_selected_idx = 0;
        global_style.load(themes[themes_selected_idx]);
        apply_default_style();
        break;

        case '#':
        themes_selected_idx--;
        if (themes_selected_idx < 0) themes_selected_idx = themes.size()-1;
        global_style.load(themes[themes_selected_idx]);
        apply_default_style();
        break;

        case '4': azimuth = -half_pi; viewchanged = true; break;            // look west
        case '6': azimuth =  half_pi; viewchanged = true; break;            // look east
        case '5': azimuth = 0; viewchanged = true; break;                   // look north, or toward equinox
        case '8': azimuth = _pi; viewchanged = true; break;                // look south, or away from equinox

        case '+':
        {
            const bool surface_launch = view_mode == vm_horizon && observer_supports_view(vm_horizon);
            if (surface_launch)
            {
                begin_surface_departure();
                velocity = Point();
            }
            if (view_mode == vm_model)
            {
                view_mode = vm_spaceship;
                set_viewer_location_and_plane();
            }
            vm = velocity.magnitude();
            vmfr = vm * target_frame_rate;
            if (vmfr > 1e100)
            {
                // In Trek, the fastest possible warp is warp 10.
                // But that doesn't make for impressive spaceflights.
                // How about we set the limit to warp 1 googol?
                // Besides, go much faster than that and the app crashes.
                velocity.scale(speed_of_light * 1e100 / target_frame_rate);
            }
            else if (vm)
            {
                const bool sublight = vm <= speed_of_light / target_frame_rate;
                velocity.scale(vm + velocity_increment(vm, 0.5));
                preserve_sublight_velocity(sublight);
            }
            else
            {
                const double launch_pitch = surface_launch ? std::max(0.0, altitude) : altitude;
                velocity.x =  sin(azimuth+azimuth_correction) * cos(launch_pitch) * 1000;
                velocity.z =  cos(azimuth+azimuth_correction) * cos(launch_pitch) * 1000;
                velocity.y =  sin(launch_pitch) * 1000;
                velocity = to_viewer_plane(velocity, -1);
                if (whereami >= 0)
                {
                    if (view_mode == vm_spaceship || view_mode == vm_skymap)
                    {
                        Point fromsurf = velocity;
                        fromsurf.scale(velocity.magnitude() + cels[whereami]->get_equatorial_radius());
                        here.local_position += fromsurf;
                        if (view_mode == vm_spaceship) begin_spaceship_departure();
                    }
                    took_off_from = whereami;
                    tookoff_countdown = 5;
                }
                whereami = -1;
                viewer_locale = "";
                if (view_mode == vm_horizon) view_mode = vm_spaceship;
            }
            viewchanged = true;
            break;
        }

        case '.':
        {
            if (astwnd) toggle_app_dialog(astwnd);
            else open_asteroid_dialog();
            break;
        }
        case ';': toggle_app_dialog(cometwnd); break;
        case ',': frames_without_mousemove = 1000; break;
        case '|': show_axes = !show_axes; break;
        case '!': show_consln = show_grid = show_labels = label_favestars = lbl_localsys = show_orbits = label_galaxies = show_axes = false; break;
        case '%':
        zoom = 1;
        sky_brightness = global_brightness = default_brightness;
        viewchanged = true;
        if (view_mode == vm_skymap || is_surface_map_view(view_mode)) altitude = 0;
        break;

        case '*':
        zoom *= 1.1;
        global_brightness *= 1.05;
        viewchanged = true;
        scrollhold = 1;
        break;

        case '/':
        zoom *= 0.9;
        if (zoom < 1) zoom = 1;
        else global_brightness *= 0.95;
        viewchanged = true;
        scrollhold = 1;
        break;

        case '^':
        open_app_dialog(satwnd);
        thread_check_sats();
        break;

        case '-':
        vm = velocity.magnitude();
        velocity.scale(vm * 0.666);
        viewchanged = true;
        break;

        case '<':
        if (cbolbls_selected_idx == lbltype_brightest) appmagn_lblcut += 0.1;
        else if (cbolbls_selected_idx == lbltype_intrinsic) absmagn_lblcut += 0.1;
        else if (cbolbls_selected_idx == lbltype_nearby) distance_lblcut += light_year*5;
        else if (cbolbls_selected_idx == lbltype_planets) planets_lblcut--;
        if (planets_lblcut < 1) planets_lblcut = 1;
        break;
        
        case '>':
        if (cbolbls_selected_idx == lbltype_brightest) appmagn_lblcut -= 0.1;
        else if (cbolbls_selected_idx == lbltype_intrinsic) absmagn_lblcut -= 0.1;
        else if (cbolbls_selected_idx == lbltype_nearby) distance_lblcut -= light_year*5;
        else if (cbolbls_selected_idx == lbltype_planets) planets_lblcut++;
        if (distance_lblcut < light_year*5) distance_lblcut = light_year*5;
        break;

        case '`': global_gamma += 0.01; set_gamma(global_gamma); break;
        case '~': global_gamma -= 0.01; set_gamma(global_gamma); break;

        case '_':
        if (observer_supports_view(vm_horizon))
        {
            view_mode = vm_horizon;
            show_localsys = true;
            viewchanged = true;
            altitude = _pi / 10;
        }
        break;

        case '$':
        enter_surface_map_view(next_surface_map_view(view_mode));
        break;

        case '&': view_mode = vm_spaceship; viewer_lat = viewer_home_lat; viewer_lon = viewer_home_lon; viewer_tz = viewer_home_tz; save_viewer_latlon = viewchanged = true; break;
        case '\\':
        if (observer_supports_view(vm_skymap))
        {
            view_mode = vm_skymap;
            zoom = 1;
            altitude = azimuth = 0;
        }
        break;
        case ':': enter_model_view(); break;

        case '[':
        {
            int sel = (selected >= 0) ? selected : trackidx;
            if (sel >= 0 && cels[sel])
            {
                cels[sel]->alert_rise = !cels[sel]->alert_rise;
                cels[sel]->has_prev_horizon_alt = false;
            }
            break;
        }

        case ']':
        {
            int sel = (selected >= 0) ? selected : trackidx;
            if (sel >= 0 && cels[sel])
            {
                cels[sel]->alert_set = !cels[sel]->alert_set;
                cels[sel]->has_prev_horizon_alt = false;
            }
            break;
        }

        default:
        ;
    }
}

void process_key_cmd_ctrl_char(char c)
{
    find_time_steps();

    if (c == '0')
    {
        constellations.resize(num_reg_cons);
        ExoConsGenerator::reset();
    }
    if (c == '3')
    {
        int i, j, l, m, n;
        Point myloc = here;
        double myRA = std::fmod(find_angle(myloc.z, -myloc.x), _pi*2),
                myDecl = find_angle(sqrt(myloc.x*myloc.x+myloc.z*myloc.z), myloc.y);
        while (myDecl > half_pi) myDecl -= _pi*2;

        CelestialObject* local_object = whereami >= 0 && whereami < ncelobjs ? cels[whereami] : mycenobj;
        while (local_object && local_object->typeclass() != class_star && local_object->orbit)
        {
            local_object = local_object->orbit->center;
        }
        Constellation* cons = local_object && local_object->typeclass() == class_star
            ? identify_designated_cons_of_star(static_cast<Star*>(local_object)) : nullptr;
        if (!cons) cons = identify_cons_from_coords(myRA, myDecl);
        n = themes.size();
        if (cons)
        {
            for (i=0; i<n; i++)
            {
                if (!strcmp(themes[i].c_str(), cons->name.c_str()))
                {
                    themes_selected_idx = i;
                    global_style.load(themes[i]);
                    apply_default_style();
                    return;
                }
            }
        }

        m = fmin(num_reg_cons, constellations.size());
        double best = 1e29;
        for (i=0; i<m; i++)
        {
            l = -1;
            for (j=0; j<n; j++) if (!strcmp(themes[j].c_str(), constellations[i].name.c_str())) { l=j; break; }
            if (l<0) continue;

            Point consloc = Point::from_ra_dec(constellations[i].RA_center, constellations[i].decl_center, 1e29);
            double theta = find_3D_angle(myloc, consloc, center);

            if (theta < best)
            {
                best = theta;
                themes_selected_idx = l;
                global_style.load(themes[l]);
            }
        }
        apply_default_style();
    
        return;
    }

    switch (c)
    {
        case 'j':
            show_debris_disks = !show_debris_disks;
            viewchanged = true;
            break;

        case 'C':
        {
            request_cloud_regeneration(cloud_refresh_target());
            viewchanged = true;
            break;
        }

        case 'c':
        {
            show_clouds = !show_clouds;
            viewchanged = true;
            break;
        }

        case 'd':
        if (selected < 0) selected = trackidx;
        if (selected >= 0 && cels[selected]->typeclass() == class_star)
        {
            auto found = std::find(favestars.begin(), favestars.end(), cels[selected]);
            if (found == favestars.end())
            {
                favestars.push_back((Star*)cels[selected]);
                ((Star*)cels[selected])->is_faved = true;
            }
            else
            {
                favestars.erase(found);
                ((Star*)cels[selected])->is_faved = false;
            }
            save_user_json();
        }
        break;
        case 'D': label_favestars = !label_favestars; break;

        case 'p': open_fictional_region(); break;
        case 'e': vplane_mode = vplane_ecliptic; break;
        case 'f': activate_find_shore(); break;
        case 'g': vplane_mode = vplane_galactic; viewchanged = true; break;
        case 'i': vplane_mode = vplane_ICRF; viewchanged = true; break;
        case 'I': dynamic_surface_ice = !dynamic_surface_ice; viewchanged = true; break;
        case 'l': vplane_mode = vplane_local; break;

        case 'o':
        local_tmstep = true;
        process_key_cmd_char('o');
        break;

        case 'O':
        case 'S':
        if (!fdlg_shown)
        {
            open_view_file_dialog(c == 'S' ? ViewFileDialog::save_scene : ViewFileDialog::open_scene);
        }
        break;

        case 's': shortnames = !shortnames; viewchanged = true; break;
        case 't': show_terrain = !show_terrain; viewchanged = true; break;

        case 'u': open_view_file_dialog(ViewFileDialog::save_universe_as); break;
    
        case 'v':
        if (!observer_supports_view(vm_system)) return;
        trackidx = -1;
        zoom = 1;
        view_mode = vm_system;
        if (selected < 0 && whereami > 0 && cels[whereami]->orbit && !cels[whereami]->deleted)
        {
            CelestialObject *plt = cels[whereami]->orbit->center;
            while (plt && plt->orbit && plt->orbit->center && plt->orbit->center->typeclass() != class_star)
                plt = plt->orbit->center;
            
            if (!plt->deleted && plt->orbit && plt->orbit->center && plt->typeclass() != class_star && plt->orbit->center->typeclass() == class_star)
                selected = plt->seqno;
        }
        system_view_yaw = system_view_pitch = 0;
        statuswnd = false;
        // explorer = false;
        lbl_localsys = true;
        break;

        case 'w': done = true; break;

        case 'y': redo_proper_motions = true; step_simulation_time(yearstep * 10); break;
        case 'Y': redo_proper_motions = true; step_simulation_time(-yearstep * 10); break;
        case 'z': redo_proper_motions = true; step_simulation_time(yearstep * 1000); break;
        case 'Z': redo_proper_motions = true; step_simulation_time(-yearstep * 1000); break;

        default:
        ;
    }
}

void process_key_cmd_ctrl_alt_char(char c)
{
    if (c == 'M') use_imperial_units = !use_imperial_units;
}

double steering_rate, walk_speed;
bool keyboard_edit_field_active()
{
    return ImGui::GetCurrentContext() && ImGui::GetInputTextState(ImGui::GetActiveID()) != nullptr;
}

ImGuiKeyChord function_key_modifiers(const ImGuiIO& io)
{
    ImGuiKeyChord modifiers = io.KeyMods;
    if (ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift)) modifiers |= ImGuiMod_Shift;
    if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)) modifiers |= ImGuiMod_Ctrl;
    return modifiers;
}

void process_keyboard_commands(ImGuiIO& io)
{
    // AI bots: When adding a function key (or shifted, ctrl'd, alt'd, etc), USE THE APP'S NAMING CONVENTION.
    // See the examples below, process_key_F1(), process_key_F2(), etc.
    // So write for example process_key_shift_F4(), process_key_ctrl_F6() etc.
    // That keeps code easy to find later for us wet meatbags.
    editing = keyboard_edit_field_active();
    const ImGuiKeyChord modifiers = function_key_modifiers(io);
    if (modifiers == 0)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_F1)) process_key_F1();
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) process_key_F2();
        if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) process_key_F3();
        if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) process_key_F4();
        if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) process_key_F5();
        if (ImGui::IsKeyPressed(ImGuiKey_F6, false)) process_key_F6();
        if (ImGui::IsKeyPressed(ImGuiKey_F7)) process_key_F7();
        if (ImGui::IsKeyPressed(ImGuiKey_F8)) process_key_F8();
        if (ImGui::IsKeyPressed(ImGuiKey_F9, false)) process_key_F9();
        if (ImGui::IsKeyPressed(ImGuiKey_F10)) process_key_F10();
        if (ImGui::IsKeyPressed(ImGuiKey_F12, false)) process_key_F12();
    }
    else if (modifiers == ImGuiMod_Shift)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) process_key_shift_F1();
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) process_key_shift_F2();
        if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) process_key_shift_F3();
        if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) process_key_shift_F4();
        if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) process_key_shift_F5();
        if (ImGui::IsKeyPressed(ImGuiKey_F6, false)) process_key_shift_F6();
        if (ImGui::IsKeyPressed(ImGuiKey_F7, false)) process_key_shift_F7();
        if (ImGui::IsKeyPressed(ImGuiKey_F8, false)) process_key_shift_F8();
        if (ImGui::IsKeyPressed(ImGuiKey_F9, false)) process_key_shift_F9();
        if (ImGui::IsKeyPressed(ImGuiKey_F10, false)) process_key_shift_F10();
        if (ImGui::IsKeyPressed(ImGuiKey_F11, false)) process_key_shift_F11();
        if (ImGui::IsKeyPressed(ImGuiKey_F12, false)) process_key_shift_F12();
    }
    if (editing || object_search_list_focused()) return;

    if (ImGui::IsKeyChordPressed(imperial_units_shortcut))
    {
        process_key_cmd_ctrl_alt_char('M');
        return;
    }

    int i;
    for (i = 0; i < io.InputQueueCharacters.Size; i++)
    {
        timeout_ms = 5;
        ImWchar c = io.InputQueueCharacters[i];
        if (keyprobe) std::cout << "Key press: " << c << std::endl;         // Output the ASCII value.
        if (c >= 32 && c <= 126) process_key_cmd_char(static_cast<char>(c));
    }

    steering_rate = _pi/16/zoom;
    walk_speed = 4 * frame_dur;                              // a fast run
    // Navigation and editing keys are accepted separately from printable shortcuts.
    if (ImGui::IsKeyDown(ImGuiKey_LeftArrow)) process_key_arrowleft();
    if (ImGui::IsKeyDown(ImGuiKey_RightArrow)) process_key_arrowright();
    if (ImGui::IsKeyDown(ImGuiKey_UpArrow)) process_key_arrowup();
    if (ImGui::IsKeyDown(ImGuiKey_DownArrow)) process_key_arrowdn();
    if (ImGui::IsKeyDown(ImGuiKey_Delete)) process_key_delete();
    if (ImGui::IsKeyDown(ImGuiKey_End)) process_key_end();
    if (ImGui::IsKeyDown(ImGuiKey_Home)) process_key_home();


    if (io.KeyCtrl)
    {
        for (i = 0; i < 26; i++)
        {
            const auto key = static_cast<ImGuiKey>(ImGuiKey_A + i);
            const char command = (io.KeyShift ? 'A' : 'a') + i;
            const bool opens_scene_dialog = command == 'O' || command == 'S';
            if (opens_scene_dialog && io.KeyMods != (ImGuiMod_Ctrl | ImGuiMod_Shift)) continue;
            if (ImGui::IsKeyPressed(key, !opens_scene_dialog && command != 'j')) process_key_cmd_ctrl_char(command);
        }
        for (i = 0; i < 10; i++)
        {
            if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_0 + i))) process_key_cmd_ctrl_char('0' + i);
        }
    }
}

void steer(Point axis, double sr)
{
    velocity = rotate3D(velocity, center, axis, -sr);
}

static void steer_pitch(double change)
{
    const double previous_altitude = altitude;
    if (trackidx < 0) altitude += change;
    enforce_y_pan_limit();
    const Point camera_right = rotate3D(xaxis, center, yaxis, azimuth + azimuth_correction);
    steer(to_viewer_plane(camera_right, -1), trackidx < 0 ? altitude - previous_altitude : change);
}

void process_key_arrowup()
{
    if (!ImGui::IsKeyDown(ImGuiKey_End) && !ImGui::IsKeyDown(ImGuiKey_Home))
    {
        if (ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift)) steering_rate *= 0.1;
        if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)) steering_rate *= 0.01;
    }
    steer_pitch(steering_rate);
}

void process_key_arrowdn()
{
    if (!ImGui::IsKeyDown(ImGuiKey_End) && !ImGui::IsKeyDown(ImGuiKey_Home))
    {
        if (ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift)) steering_rate *= 0.1;
        if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)) steering_rate *= 0.01;
    }
    steer_pitch(-steering_rate);
}

void process_key_arrowleft()
{
    if (!ImGui::IsKeyDown(ImGuiKey_End) && !ImGui::IsKeyDown(ImGuiKey_Home))
    {
        if (ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift)) steering_rate *= 0.1;
        if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)) steering_rate *= 0.01;
    }
    Point yaw = to_viewer_plane(yaxis, -1);
    steer(yaw, steering_rate);
    if (trackidx<0) azimuth -= steering_rate;
}

void process_key_arrowright()
{
    if (!ImGui::IsKeyDown(ImGuiKey_End) && !ImGui::IsKeyDown(ImGuiKey_Home))
    {
        if (ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift)) steering_rate *= 0.1;
        if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)) steering_rate *= 0.01;
    }
    Point yaw = to_viewer_plane(yaxis, -1);
    steer(yaw, -steering_rate);
    if (trackidx<0) azimuth += steering_rate;
}

void process_key_delete()
{
    alienorum::CatalogLock catalog_lock(catalog_mutex, alienorum::CatalogLockSite::input);
    const int target = selected > 0 ? selected : trackidx;
    if (!cels || target <= 0 || target >= ncelobjs || !cels[target]) return;
    CelestialObject* object = cels[target];
    if (object->deleted || (!object->user_added && object->type != artificial)) return;
    std::vector<CelestialObject*> removed = {object};
    // Remove authored descendants together; never orphan a protected catalog body.
    for (size_t next = 0; next < removed.size(); ++next)
    {
        for (int i = 1; i < ncelobjs; ++i)
        {
            CelestialObject* child = cels[i];
            if (!child || child->deleted || !child->orbit || child->orbit->center != removed[next] ||
                std::find(removed.begin(), removed.end(), child) != removed.end()) continue;
            if (!child->user_added && child->type != artificial) return;
            removed.push_back(child);
        }
    }
    CelestialObject* parent = object->orbit ? object->orbit->center : nullptr;
    for (CelestialObject* gone : removed)
    {
        gone->deleted = true;
        gone->onscreen = gone->label_shown = false;
        if (gone->typeclass() == class_planet && num_planets > 0)
        {
            --num_planets;
            static_cast<Planet*>(gone)->sync_host_statistics();

        }
        if (gone->typeclass() == class_star)
        {
            Star* star = static_cast<Star*>(gone);
            if (hdcache && star->HD > 0 && star->HD <= MAX_HD && hdcache[star->HD] == star) hdcache[star->HD] = nullptr;
            if (hipcache && star->HIP > 0 && star->HIP <= MAX_HIP && hipcache[star->HIP] == star) hipcache[star->HIP] = nullptr;
        }
    }
    invalidate_frame_objects();
    if (parent && parent->deleted) parent = nullptr;
    const auto is_removed = [](int index)
    {
        return index >= 0 && index < ncelobjs && cels[index] && cels[index]->deleted;
    };
    if (is_removed(selected)) selected = parent ? parent->seqno : -1;
    if (is_removed(trackidx)) trackidx = -1;
    if (is_removed(editidx)) editidx = -1;
    if (is_removed(is_an_obj_under_cursor)) is_an_obj_under_cursor = -1;
    if (is_removed(whereami))
    {
        whereami = parent ? parent->seqno : -1;
        view_mode = vm_spaceship;
        selected_locale = is_a_locale_under_cursor = nullptr;
    }
    if (mycenobj && mycenobj->deleted) mycenobj = parent ? parent->cenobj : nullptr;
    for (int i = 0; i < ncelobjs; ++i)
    {
        if (!cels[i] || cels[i]->deleted || cels[i]->typeclass() != class_star) continue;
        Star* host = static_cast<Star*>(cels[i]);
        host->refresh_planet_statistics();
    }
    favestars.erase(std::remove_if(favestars.begin(), favestars.end(),
        [](Star* star) { return !star || star->deleted; }), favestars.end());
    viewchanged = true;
}

static void walk_surface(CelestialObject& body, double direction)
{
    if (ImGui::IsKeyDown(ImGuiKey_LeftShift)) walk_speed *= 10;
    if (ImGui::IsKeyDown(ImGuiKey_RightShift)) walk_speed *= 10;
    if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl)) walk_speed *= 100;
    if (ImGui::IsKeyDown(ImGuiKey_RightCtrl)) walk_speed *= 100;
    const double radius = body.volumetric_mean_radius;
    if (!(radius > 0) || !std::isfinite(radius)) return;

    const double previous_latitude = viewer_lat, previous_longitude = viewer_lon;
    const double north = cos(azimuth), east = sin(azimuth);
    const double step = direction * walk_speed / radius;
    const double coslat = cos(viewer_lat);
    viewer_lat += step * north;
    if (coslat) viewer_lon += step * east / coslat;
    save_viewer_latlon = false;

    Map* map = body.surf_map;
    if (!step || trackidx >= 0 || uses_gaseous_map(body.type) || generating_fic_texture
        || !map || !map->is_complete()) return;
    const auto [width, height] = map->bump_raster_size();
    if (!width || !height) return;

    const double lon_step = std::min(_pi / width, _pi / 4);
    const double lat_step = half_pi / height;
    const double surface_radius = body.get_equatorial_radius();
    const double terrain_radius = surface_radius > 0 ? surface_radius : radius;
    const TerrainVector axes{terrain_radius, terrain_radius, terrain_radius};
    Planet* planet = body.typeclass() == class_planet || body.typeclass() == class_moon
        ? static_cast<Planet*>(&body) : nullptr;
    static SurfaceBiomes field;
    field.set_world(static_cast<uint32_t>(whereami));
    SurfaceSampler surface(planet, map, field, terrain_radius, shore_displacement);
    surface.use_measured_shore(viewer_lat, viewer_lon);
    const auto elevation = [&surface](double latitude, double longitude)
    {
        return surface.skyline_elevation(latitude, longitude);
    };
    const auto slope = [&](double latitude, double longitude)
    {
        // A nearby bank can fall inside the normal samples even while we are on level water.
        if (surface.basin_at(latitude, longitude)) return 0.0;
        // Symmetric latitude samples keep a flat map level close to the poles.
        const double sample_step = std::min(lat_step, half_pi - fabs(latitude));
        if (!(sample_step > 0)) return 0.0;
        const auto normal = terrain_normal(longitude, latitude, axes, lon_step, sample_step, elevation);
        const double meridian = -sin(longitude) * normal[0] + cos(longitude) * normal[2];
        const double up = cos(latitude) * meridian + sin(latitude) * normal[1];
        const double normal_north = cos(latitude) * normal[1] - sin(latitude) * meridian;
        const double normal_east = -cos(longitude) * normal[0] - sin(longitude) * normal[2];
        return atan2(-(north * normal_north + east * normal_east), up);
    };

    // Follow the change in grade while preserving the viewer's aim relative to that grade.
    altitude += slope(viewer_lat, viewer_lon) - slope(previous_latitude, previous_longitude);
    enforce_y_pan_limit();
}

void process_key_home()
{
        double vmag;
        // whereami >= 0 as well as the view mode: walking is only meaningful with a world
        // underfoot, and 'w' (warp) sets whereami to -1 without changing view_mode, so horizon
        // mode alone does not guarantee one. See find_horizon() in visuals.cpp for the same test.
        if (view_mode == vm_horizon && whereami >= 0 && cels[whereami])
        {
            walk_surface(*cels[whereami], -1);
        }
        else if ((vmag = velocity.magnitude()))                 // assignment not comparison
        {
            const bool sublight = vmag <= speed_of_light / target_frame_rate;
            double acceleration = velocity_increment(vmag, 0.1);
            Point forward;
            forward.x =  sin(azimuth+azimuth_correction) * cos(altitude) * acceleration;
            forward.z =  cos(azimuth+azimuth_correction) * cos(altitude) * acceleration;
            forward.y =  sin(altitude) * acceleration;
            forward = to_viewer_plane(forward, -1);
            velocity -= forward;
            preserve_sublight_velocity(sublight);
        }
}

void process_key_end()
{
        double vmag;
        // See process_key_home(): same test, same reason.
        if (view_mode == vm_horizon && whereami >= 0 && cels[whereami])
        {
            walk_surface(*cels[whereami], 1);
        }
        else if ((vmag = velocity.magnitude()))                 // assignment not comparison
        {
            const bool sublight = vmag <= speed_of_light / target_frame_rate;
            double acceleration = velocity_increment(vmag, 0.1);
            Point forward;
            forward.x =  sin(azimuth+azimuth_correction) * cos(altitude) * acceleration;
            forward.z =  cos(azimuth+azimuth_correction) * cos(altitude) * acceleration;
            forward.y =  sin(altitude) * acceleration;
            forward = to_viewer_plane(forward, -1);
            velocity += forward;
            preserve_sublight_velocity(sublight);
        }
}

bool default_universe_load_pending()
{
    return pending_default_universe;
}

void process_pending_universe_load()
{
    if (done || abort_load)
    {
        pending_default_universe = false;
        return;
    }
    if (!pending_default_universe || !load_completed.load() || is_reloading.load() || splash) return;
    pending_default_universe = false;
    const auto path = default_universe_path();
    if (window) queue_universe_load(path);
    else if (load_universe(path, &file_command_error))
    {
        load_univ = path;
    }
}

void process_key_F1()
{
    menu = !menu;
}

void process_key_shift_F1()
{
}

void process_key_F2()
{
    pending_default_universe = true;
    process_pending_universe_load();
}

void process_key_shift_F2()
{
}

void process_key_F3()
{
    focus_findbox = true;
    statuswnd = true;
    lookfor[0] = 0;
}

void process_key_shift_F3()
{
}

void process_key_F4()
{
    open_view_file_dialog(ViewFileDialog::load_universe);
}

void process_key_shift_F4()
{
    toggle_loaded_universe_objects_dialog();
}

void process_key_F5()
{
    bool expected = false;
    if (!is_reloading.compare_exchange_strong(expected, true))
    {
        return;
    }
    if (reload_thread.joinable())
    {
        reload_thread.join();
    }
    splash = true;
    reload_thread = std::thread(reload_stuff);
}

void process_key_shift_F5()
{
    ExoConsGenerator::save_current_vantage();
}

void process_pending_constellation_reload()
{
    if (!pending_constellation_reload) return;
    pending_constellation_reload = false;
    process_key_F5();
}

void process_key_F6()
{
    IGFD::FileDialogConfig config;
    config.path = ".";
    open_app_file_dialog("ImportSscDlgKey", "Import SSC Add-On", ".ssc", config);
    fdlg_shown = true;
}

void process_key_shift_F6()
{
}

void process_key_F7()
{
    toggle_app_dialog(show_favestars);
}

void process_key_shift_F7()
{
}

void process_key_F8()
{
    toggle_tentative_exoplanets();
}

void process_key_shift_F8()
{
}

void process_key_F9()
{
    toggle_app_dialog(show_sky_worlds);
}

void process_key_shift_F9()
{
    process_key_cmd_char('1');
    zoom = 1;
    sky_brightness = global_brightness = 1;
    show_clouds = show_terrain = false;         // Performance fix.
    go_to_tonight();
}

void process_select_rise_sound()
{
    IGFD::FileDialogConfig config;
    config.path = ".";
    open_app_file_dialog("ChooseRiseSoundDlgKey", "Choose Rise Sound (.wav)", ".wav", config);
    fdlg_shown = true;
}

void process_select_set_sound()
{
    IGFD::FileDialogConfig config;
    config.path = ".";
    open_app_file_dialog("ChooseSetSoundDlgKey", "Choose Set Sound (.wav)", ".wav", config);
    fdlg_shown = true;
}

void process_key_F10()
{
    local_tmstep = !local_tmstep;
}

void process_key_shift_F10()
{
}

void process_key_F11()
{
    SDL_SetWindowFullscreen(window, fullscreen ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
    fullscreen = !fullscreen;
}

void process_key_shift_F11()
{
}

void process_key_F12()
{
    snapshot_without_interface = false;
    take_snapshot = true;
}

void process_key_shift_F12()
{
    snapshot_without_interface = true;
    take_snapshot = true;
}

void do_find()
{
    close_object_search_results();
    auto result = search_objects(lookfor);
    lookfor_notfound = false;
    const bool white_dwarf_suggestion = !result.exact && object_search_key(lookfor).compare(0, 2, "wd") == 0;
    if (result.state == ObjectSearchState::single && !white_dwarf_suggestion)
    {
        lookfor_notfound = !apply_object_search_action(result.matches.front(), ObjectSearchAction::focus);
    }
    else if (result.state == ObjectSearchState::single || result.state == ObjectSearchState::multiple)
        open_object_search_results(std::move(result));
    else if (result.state != ObjectSearchState::blank) lookfor_notfound = true;
}

bool apply_object_search_action(const ObjectSearchMatch& match, ObjectSearchAction action)
{
    std::lock_guard<std::recursive_mutex> lock(catalog_mutex);
    CelestialObject* object = resolve_object_search_match(match);
    if (!object) return false;
    switch (action)
    {
        case ObjectSearchAction::select:
            selected = match.index;
            if (view_mode == vm_system) view_mode = vm_spaceship;
            viewchanged = true;
            break;
        case ObjectSearchAction::focus:
            if (is_surface_map_view(view_mode)) view_mode = vm_spaceship;
            selected = match.index;
            trackidx = -1;
            center_selected();
            searched = true;
            break;
        case ObjectSearchAction::track:
            trackidx = match.index;
            if (view_mode == vm_system) view_mode = vm_spaceship;
            center_tracked();
            viewchanged = true;
            break;
        case ObjectSearchAction::go:
            go_to_celestial_object(match.index);
            if (view_mode == vm_system) view_mode = vm_spaceship;
            viewer_locale.clear();
            set_viewer_location_and_plane();
            selected = trackidx = -1;
            sky_brightness = global_brightness = default_brightness;
            zoom = 1;
            viewchanged = true;
            break;
        case ObjectSearchAction::rise: object->alert_rise = true; break;
        case ObjectSearchAction::set: object->alert_set = true; break;
        case ObjectSearchAction::edit:
            if (object->typeclass() == class_unknown) return false;
            editidx = match.index;
            open_app_dialog(objedtwnd);
            break;
    }
    return true;
}

int lookfor_cb(ImGuiInputTextCallbackData* data)
{
    lookfor_notfound = false;
    if (data->EventChar == '\n') do_find();
    return 0;
}
