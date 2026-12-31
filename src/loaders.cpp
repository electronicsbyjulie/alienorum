#include "sky_brightness.h"
#include "debris_disks.h"
#include "classes/browncatalog.h"
#include "catalog_lock_trace.h"
#include "performance_options.h"
#include "classes/cloudclimate.h"
#include "classes/planetinference.h"
#include "classes/texturegeneration.h"
#include "background_file.h"
#include "universe_load_progress.h"

#include "loaders.h"
#include "housekeeping.h"
#include "classes/cons.h"
#include "classes/exocons.h"
#include "classes/surfacephase.h"
#include <cstdlib>
#include <unordered_map>
#include <string_view>
#include <condition_variable>
#include <deque>
#include <thread>
#include <algorithm>
#include <exception>
#include <memory>
#include <future>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>
#ifdef _WIN32
#include <shlobj.h>
#endif

using namespace alienorum;

int sats_added = 0, sat_errors = 0;
std::atomic<bool> batch_sats_running{false};

namespace
{
    std::mutex texture_tasks_mutex;
    std::condition_variable texture_tasks_finished;

    struct TextureLoadTicket
    {
        ~TextureLoadTicket()
        {
            std::lock_guard<std::mutex> lock(texture_tasks_mutex);
            texture_loads_pending--;
            texture_tasks_finished.notify_all();
        }
    };

    class TextureWorkerPool
    {
        std::condition_variable available;
        std::deque<std::function<void()>> tasks;
        std::vector<std::thread> workers;
        bool stopping = false;

        void run()
        {
            while (true)
            {
                std::function<void()> task;
                {
                    std::unique_lock<std::mutex> lock(texture_tasks_mutex);
                    available.wait(lock, [&]() { return stopping || !tasks.empty(); });
                    if (tasks.empty() && stopping) return;
                    task = std::move(tasks.front());
                    tasks.pop_front();
                }
                TextureLoadTicket ticket;
                try
                {
                    task();
                }
                catch (const std::exception& error)
                {
                    std::cerr << "Texture task failed: " << error.what() << std::endl;
                }
                catch (...)
                {
                    std::cerr << "Texture task failed with an unknown exception." << std::endl;
                }
                task = {};
            }
        }

        public:
        ~TextureWorkerPool()
        {
            {
                std::lock_guard<std::mutex> lock(texture_tasks_mutex);
                stopping = true;
                available.notify_all();
            }
            for (auto& worker : workers) worker.join();
        }

        bool submit(std::function<void()> task)
        {
            std::lock_guard<std::mutex> lock(texture_tasks_mutex);
            if (stopping || abort_load.load()) return false;
            if (workers.empty())
            {
                const unsigned limit = std::max(1u, std::min(4u, std::thread::hardware_concurrency()/2));
                workers.reserve(limit);
                for (unsigned index = 0; index < limit; ++index)
                {
                    try
                    {
                        workers.emplace_back([this]() { run(); });
                    }
                    catch (...)
                    {
                        if (workers.empty()) throw;
                        break;
                    }
                }
            }
            tasks.push_back(std::move(task));
            ++texture_loads_pending;
            available.notify_one();
            return true;
        }
    };

    struct BatchSatTicket
    {
        ~BatchSatTicket() { batch_sats_running = false; }
    };
}

bool spawn_texture_task(std::function<void()> task)
{
    static TextureWorkerPool pool;
    return pool.submit(std::move(task));
}

void wait_for_texture_tasks()
{
    std::unique_lock<std::mutex> lock(texture_tasks_mutex);
    texture_tasks_finished.wait(lock, []() { return texture_loads_pending.load() == 0; });
}

// Called under the catalog lock on the rendering thread.
void refresh_earth_clouds()
{
    struct RefreshState
    {
        std::mutex mutex;
        bool active = false;
        std::unique_ptr<Map> ready;
        std::chrono::steady_clock::time_point next{};
    };
    static RefreshState state;
    std::lock_guard<std::mutex> guard(state.mutex);
    if (state.active || abort_load.load()) return;
    if (texture_loads_pending.load() != 0) return;

    const auto now = std::chrono::steady_clock::now();
    if (!state.ready && now < state.next) return;
    Planet* earth = nullptr;
    for (int i = 0; cels[i]; ++i)
    {
        if (!cels[i]->deleted && cels[i]->typeclass() == class_planet && !strcmp(cels[i]->name, "Earth"))
        {
            earth = static_cast<Planet*>(cels[i]);
            break;
        }
    }
    if (!earth)
    {
        state.next = now + std::chrono::seconds(30);
        return;
    }
    if (state.ready)
    {
        state.ready->set_owner(earth);
        delete earth->cloud_map;
        earth->cloud_map = state.ready.release();
        earth->has_real_maps = true;
        viewchanged = true;
    }
    if (now < state.next) return;
    state.next = now + std::chrono::seconds(30);
    if (radio_silence || earth->static_clouds || earth->cloud_map_url.empty()) return;
    const auto url = earth->cloud_map_url;
    const bool png = url.size() >= 4 && !strcasecmp(url.substr(url.size() - 4).c_str(), ".png");
    const std::string path = std::string("maps") + _FSSTR + "Earth_clouds" + (png ? ".png" : ".jpg");
    state.active = true;
    try
    {
        if (!spawn_texture_task([url, path, png, earth]()
        {
            std::unique_ptr<Map> map;
            try
            {
                if (check_and_download_clouds(url, path))
                {
                    map = std::make_unique<Map>(earth);
                    const bool loaded = png ? map->load_from_png(path) : map->load_from_jpeg(path);
                    if (!loaded || !map->is_complete()) map.reset();
                }
            }
            catch (...)
            {
                map.reset();
            }
            std::lock_guard<std::mutex> result_guard(state.mutex);
            state.ready = std::move(map);
            state.active = false;
        })) state.active = false;
    }
    catch (...)
    {
        state.active = false;
    }
}

namespace
{
    struct CloudRegeneration
    {
        CelestialObject* target = nullptr;
        int index = -1;
        Map* original = nullptr;
        std::unique_ptr<Map> ready;
        bool complete = false, clear = false, transparent = true, overcast = false;
    };
    std::mutex cloud_regeneration_mutex;
    std::vector<std::shared_ptr<CloudRegeneration>> cloud_regenerations;
}

bool request_cloud_regeneration(CelestialObject* object)
{
    if (!object || (object->typeclass() != class_planet && object->typeclass() != class_moon)
        || object->deleted || abort_load.load()) return false;
    auto* planet = static_cast<Planet*>(object);
    // Earth always uses the existing download path, including its persistent three-hour gate.
    // No image, attempt reservation, URL, or timestamp is cleared by a manual refresh.
    if (planet->home_world || !strcmp(planet->name, "Earth"))
    {
        if (planet->static_clouds || planet->cloud_map_url.empty()) return false;
        refresh_earth_clouds();
        return true;
    }
    if (!uses_rocky_map(planet->type) || !std::isfinite(planet->get_surface_pressure()) || planet->get_surface_pressure() <= 0
        || !std::isfinite(planet->mass) || !(planet->mass > 0)
        || !std::isfinite(planet->volumetric_mean_radius) || !(planet->volumetric_mean_radius > 0) || !planet->fictitious_map_height
        || !planet->cloud_map_url.empty()
        || texture_loads_pending.load() != 0) return false;
    std::lock_guard<std::mutex> guard(cloud_regeneration_mutex);
    for (const auto& job : cloud_regenerations)
    {
        if (job->target == object) return false;
    }
    auto working = std::make_shared<Planet>();
    if (!working->from_json(planet->to_json())) return false;
    working->rendering_saved_parameters = true;
    working->location = planet->location;
    working->cenobj = planet->cenobj;
    if (working->orbit && planet->orbit) working->orbit->center = planet->orbit->center;
    working->fictitious_map_height = planet->fictitious_map_height;
    working->m_bump_scale = planet->m_bump_scale;
    working->cloud_epoch = simnow;
    working->weather_revision = ++planet->weather_revision;
    working->cloud_climate_snapshot = std::make_shared<LocalClimate>(planet->current_local_climate(true));
    auto job = std::make_shared<CloudRegeneration>();
    job->target = object;
    job->index = object->seqno;
    job->original = object->cloud_map;
    cloud_regenerations.push_back(job);
    try
    {
        if (spawn_texture_task([working, job]()
        {
            std::unique_ptr<Map> map;
            bool clear = false;
            try
            {
                clear = !CloudClimate::prepare(*working).valid;
                if (!clear) map = std::make_unique<Map>(working.get());
                if (map && (!map->generate_water_cloud_map(working.get()) || !map->is_complete())) map.reset();
                if (map) map->set_owner(nullptr);
            }
            catch (...)
            {
                map.reset();
            }
            std::lock_guard<std::mutex> result_guard(cloud_regeneration_mutex);
            job->ready = std::move(map);
            job->clear = clear;
            job->transparent = clear || working->transparent_clouds;
            job->overcast = !clear && working->overcast;
            job->complete = true;
        })) return true;
    }
    catch (...)
    {
    }
    cloud_regenerations.pop_back();
    return false;
}

void publish_regenerated_clouds()
{
    std::lock_guard<std::mutex> guard(cloud_regeneration_mutex);
    for (auto it = cloud_regenerations.begin(); it != cloud_regenerations.end();)
    {
        auto& job = **it;
        if (!job.complete)
        {
            ++it;
            continue;
        }
        if ((job.ready || job.clear) && job.index >= 0 && job.index < ncelobjs && cels[job.index] == job.target
            && !job.target->deleted && job.target->cloud_map == job.original)
        {
            if (job.ready) job.ready->set_owner(job.target);
            delete job.target->cloud_map;
            job.target->cloud_map = job.ready.release();
            job.target->transparent_clouds = job.transparent;
            job.target->overcast = job.overcast;
            job.target->update_texture_color();
            viewchanged = true;
        }
        it = cloud_regenerations.erase(it);
    }
}

TextureGenerationOptions alienorum::texture_generation_options(const CelestialObject* object)
{
    if (objedtwnd && cels && editidx >= 0 && editidx < ncelobjs && cels[editidx] == object)
        return {randomize_txgen, show_taucalc};
    return {};
}

void spawn_texture_load(CelestialObject *cel)
{
    if (!cel || cel->looked_for_maps || abort_load.load()) return;
    if (cel->typeclass() == class_planet) static_cast<Planet*>(cel)->ensure_environment();
    cel->looked_for_maps = true;            // Prevent spawning infinite threads and crashing the system.
    try
    {
        const auto options = texture_generation_options(cel);
        if (!spawn_texture_task([cel, options]()
        {
            const ScopedTextureGenerationOptions generation(options);
            load_textures(cel);
        })) cel->looked_for_maps = false;
    }
    catch (...)
    {
        cel->looked_for_maps = false;
        throw;
    }
}

static void complete_ring_textures(CelestialObject* cel)
{
    if (!cel || cel->typeclass() != class_planet) return;
    auto* planet = static_cast<Planet*>(cel);
    const double radius = planet->volumetric_mean_radius, outer = planet->ring_radius;
    if (!std::isfinite(radius) || radius <= 0 || !std::isfinite(outer) || outer <= radius
        || !std::isfinite(planet->ring_inner_radius) || planet->ring_inner_radius < 0
        || planet->ring_inner_radius >= outer || !std::isfinite(planet->ring_mean_opacity)) return;
    const bool color_complete = planet->ring_map && planet->ring_map->is_complete();
    const bool opacity_complete = planet->ringx_map && planet->ringx_map->is_complete();
    if (color_complete && opacity_complete) return;

    // Stage both generated channels without replacing an existing supplied texture.
    planet->randomize();
    Planet generated;
    generated.rnd_seed = planet->rnd_seed;
    generated.ring_map = new Map(planet);
    generated.ringx_map = new Map(planet);
    const int resolution = static_cast<int>(std::clamp(outer / radius * 1024, 32.0, 16384.0));
    generated.ring_map->generate_ring_map(&generated, resolution, planet->ring_inner_radius / outer,
        std::clamp(planet->ring_mean_opacity, 0.0, 1.0), generated.ringx_map);
    if (!generated.ring_map->is_complete() || !generated.ringx_map->is_complete()) return;
    if (!color_complete)
    {
        delete planet->ring_map;
        planet->ring_map = generated.ring_map;
        generated.ring_map = nullptr;
    }
    if (!opacity_complete)
    {
        delete planet->ringx_map;
        planet->ringx_map = generated.ringx_map;
        generated.ringx_map = nullptr;
    }
}

void load_textures(CelestialObject* cel)
{
    if (cel->typeclass() == class_planet) static_cast<Planet*>(cel)->ensure_environment();
    const ScopedTextureGenerationOptions generation(cel);
    bool calibrated_bump_loaded = false;
    if ((cel->typeclass() == class_planet || cel->typeclass() == class_moon)
        && !uses_rocky_map(cel->type) && !uses_gaseous_map(cel->type))
    {
        static_cast<Planet*>(cel)->classify();
    }
    if (render_saved_planet(cel, [](CelestialObject* working) { load_textures(working); })) return;
    std::string filename;

    if (!cel->ignore_map_files)                 // For regenerating exoplanet textures.
    {
        std::string cloud_jpg = (std::string)"maps" + _FSSTR + (std::string)cel->name + "_clouds.jpg";
        std::string cloud_png = (std::string)"maps" + _FSSTR + (std::string)cel->name + "_clouds.png";
        bool prefer_png = false;

        cel_obj_class ccls = cel->typeclass();
        if (ccls == class_planet || ccls == class_moon)
        {
            Planet *p = (Planet*)cel;
            if (p->cloud_map_url.size())
            {
                prefer_png = (p->cloud_map_url.size() >= 4 && !strcasecmp(p->cloud_map_url.substr(p->cloud_map_url.size() - 4).c_str(), ".png"));
                check_and_download_clouds(p->cloud_map_url, prefer_png ? cloud_png : cloud_jpg, p->static_clouds);
            }
        }

        if (prefer_png)
        {
            if (file_exists(cloud_png.c_str()))
            {
                Map *map = new Map(cel);
                if (map->load_from_png(cloud_png) && map->is_complete())
                {
                    if (cel->cloud_map && cel->cloud_map != map)
                    {
                        delete cel->cloud_map;
                    }
                    cel->cloud_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                    std::remove(cloud_png.c_str());
                    std::string ts = (std::string)"maps" + _FSSTR + (std::string)cel->name + "_clouds.timestamp";
                    std::remove(ts.c_str());
                }
            }
            else if (file_exists(cloud_jpg.c_str()))
            {
                Map *map = new Map(cel);
                if (map->load_from_jpeg(cloud_jpg) && map->is_complete())
                {
                    if (cel->cloud_map && cel->cloud_map != map)
                    {
                        delete cel->cloud_map;
                    }
                    cel->cloud_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                    std::remove(cloud_jpg.c_str());
                    std::string ts = (std::string)"maps" + _FSSTR + (std::string)cel->name + "_clouds.timestamp";
                    std::remove(ts.c_str());
                }
            }
        }
        else
        {
            if (file_exists(cloud_jpg.c_str()))
            {
                Map *map = new Map(cel);
                if (map->load_from_jpeg(cloud_jpg) && map->is_complete())
                {
                    if (cel->cloud_map && cel->cloud_map != map)
                    {
                        delete cel->cloud_map;
                    }
                    cel->cloud_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                    std::remove(cloud_jpg.c_str());
                    std::string ts = (std::string)"maps" + _FSSTR + (std::string)cel->name + "_clouds.timestamp";
                    std::remove(ts.c_str());
                }
            }
            else if (file_exists(cloud_png.c_str()))
            {
                Map *map = new Map(cel);
                if (map->load_from_png(cloud_png) && map->is_complete())
                {
                    if (cel->cloud_map && cel->cloud_map != map)
                    {
                        delete cel->cloud_map;
                    }
                    cel->cloud_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                    std::remove(cloud_png.c_str());
                    std::string ts = (std::string)"maps" + _FSSTR + (std::string)cel->name + "_clouds.timestamp";
                    std::remove(ts.c_str());
                }
            }
        }

        filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_surf.jpg";
        if (ccls == class_planet || ccls == class_moon)
        {
            const auto& url = static_cast<Planet*>(cel)->surface_map_url;
            if (!url.empty() && !file_exists(filename.c_str()))
                download_file(url, filename);
        }
        if (file_exists(filename.c_str()))
        {
            Map *map = new Map(cel);
            if (map->load_from_jpeg(filename))
            {
                if (cel->surf_map && cel->surf_map != map)
                {
                    delete cel->surf_map;
                }
                cel->surf_map = map;
                cel->has_real_maps = true;
            }
            else
            {
                delete map;
            }
        }
        else
        {
            filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_surf.png";
            if (file_exists(filename.c_str()))
            {
                Map *map = new Map(cel);
                if (map->load_from_png(filename))
                {
                    if (cel->surf_map && cel->surf_map != map)
                    {
                        delete cel->surf_map;
                    }
                    cel->surf_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                }
            }
        }

        if (cel->surf_map)
        {
            cel_obj_class cls = cel->typeclass();
            if (cls == class_planet || cls == class_moon)
            {
                Planet *p = (Planet*)cel;
                const std::string bump_base = std::string("maps") + _FSSTR + cel->name + "_bump";
                const double bump_scale = p->estimate_bump_scale();
                bool loaded = false;
                // An explicit calibration selects the bundled numeric PNG ahead of an old JPEG cache.
                if (std::isfinite(p->bump_height) && file_exists((bump_base + ".png").c_str()))
                {
                    loaded = cel->surf_map->load_calibrated_bump(bump_base + ".png", bump_scale, p->bump_offset);
                    calibrated_bump_loaded = loaded;
                    if (!loaded) loaded = cel->surf_map->load_from_png(bump_base + ".png", true, bump_scale, p->bump_offset);
                }
                if (!loaded && file_exists((bump_base + ".jpg").c_str()))
                {
                    loaded = cel->surf_map->load_from_jpeg(bump_base + ".jpg", true, bump_scale, p->bump_offset);
                }
                if (!loaded && file_exists((bump_base + ".png").c_str()))
                {
                    loaded = cel->surf_map->load_from_png(bump_base + ".png", true, bump_scale, p->bump_offset);
                }
                if (loaded)
                {
                    p->m_bump_scale = bump_scale;
                    cel->has_real_maps = true;
                }
            }
        }

        filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_night.jpg";
        if (file_exists(filename.c_str()))
        {
            Map *map = new Map(cel);
            if (map->load_from_jpeg(filename))
            {
                if (cel->night_map && cel->night_map != map)
                {
                    delete cel->night_map;
                }
                cel->night_map = map;
                cel->has_real_maps = true;
            }
            else
            {
                delete map;
            }
        }
        else
        {
            filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_night.png";
            if (file_exists(filename.c_str()))
            {
                Map *map = new Map(cel);
                if (map->load_from_png(filename))
                {
                    if (cel->night_map && cel->night_map != map)
                    {
                        delete cel->night_map;
                    }
                    cel->night_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                }
            }
        }

        cel_obj_class cls = cel->typeclass();

        if (cls == class_planet)
        {
            Planet *p = (Planet*)cel;
            filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_ring.jpg";
            if (file_exists(filename.c_str()))
            {
                if (!p->ring_radius)
                {
                    p->generate_ring_parameters(true);
                }
                Map *map = new Map(cel);
                if (map->load_from_jpeg(filename))
                {
                    if (cel->ring_map && cel->ring_map != map)
                    {
                        delete cel->ring_map;
                    }
                    cel->ring_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                }
            }
            else
            {
                filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_ring.png";
                if (file_exists(filename.c_str()))
                {
                    if (!p->ring_radius)
                    {
                        p->generate_ring_parameters(true);
                    }
                    Map *map = new Map(cel);
                    if (map->load_from_png(filename))
                    {
                        if (cel->ring_map && cel->ring_map != map)
                        {
                            delete cel->ring_map;
                        }
                        cel->ring_map = map;
                        cel->has_real_maps = true;
                    }
                    else
                    {
                        delete map;
                    }
                }
            }

            filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_ringx.jpg";
            if (file_exists(filename.c_str()))
            {
                if (!p->ring_radius)
                {
                    p->generate_ring_parameters(true);
                }
                Map *map = new Map(cel);
                if (map->load_from_jpeg(filename))
                {
                    if (cel->ringx_map && cel->ringx_map != map)
                    {
                        delete cel->ringx_map;
                    }
                    cel->ringx_map = map;
                    cel->has_real_maps = true;
                }
                else
                {
                    delete map;
                }
            }
            else
            {
                filename = (std::string)"maps" + _FSSTR + (std::string)cel->name + (std::string)"_ringx.png";
                if (file_exists(filename.c_str()))
                {
                    if (!p->ring_radius)
                    {
                        p->generate_ring_parameters(true);
                    }
                    Map *map = new Map(cel);
                    if (map->load_from_png(filename))
                    {
                        if (cel->ringx_map && cel->ringx_map != map)
                        {
                            delete cel->ringx_map;
                        }
                        cel->ringx_map = map;
                        cel->has_real_maps = true;
                    }
                    else
                    {
                        delete map;
                    }
                }
            }
        }
    }

    cel->looked_for_maps = true;
    cel->ignore_map_files = false;          // one-time use.

    if (cel->type != lavaworld && !cel->has_real_maps && cel->night_map && cel->typeclass() != class_star)
    {
        delete cel->night_map;
        cel->night_map = nullptr;
    }

    if (uses_gaseous_map(cel->type) && !cel->cloud_map)
    {
        cel->cloud_map = new Map(cel);
        cel->cloud_map->generate_gas_giant_map(cel);
    }
    else if (uses_rocky_map(cel->type) && !cel->surf_map)
    {
        cel->surf_map = new Map(cel);
        if (cel->type == lavaworld)
        {
            cel->surf_map->generate_lava_map(cel);
            if (!cel->night_map) cel->night_map = new Map(cel);
            cel->night_map->generate_lava_map(cel, true);
        }
        else
        {
            cel->surf_map->generate_rocky_map(cel);
        }
    }
    else if (!cel->surf_map && !cel->cloud_map)
    {
        switch (stellar_regime(cel))
        {
            case regime_degenerate:
            case regime_stellar:
            case regime_substellar:
                cel->surf_map = new Map(cel);
                cel->surf_map->generate_stellar_map(cel);
                break;


            default:
                break;
        }
    }

    // A moon can have a measured shape without an imported color texture.
    if (!cel->ignore_map_files && !calibrated_bump_loaded && cel->surf_map
        && (cel->typeclass() == class_planet || cel->typeclass() == class_moon))
    {
        auto* planet = static_cast<Planet*>(cel);
        const std::string numeric_map = std::string("maps") + _FSSTR + cel->name + "_bump.png";
        if (std::isfinite(planet->bump_height) && file_exists(numeric_map.c_str())
            && cel->surf_map->load_calibrated_bump(numeric_map, planet->estimate_bump_scale(), planet->bump_offset))
        {
            planet->m_bump_scale = planet->estimate_bump_scale();
            cel->has_real_maps = true;
        }
    }

    if (auto* planet = dynamic_cast<Planet*>(cel)) planet->ensure_vegetation_color();
    cel->generate_water_clouds();
    complete_ring_textures(cel);
    cel->update_texture_color();
}

void save_textures(CelestialObject* cel)
{
    std::string mapfname;
    if (cel->surf_map)
    {
        mapfname = std::string("maps") + _FSSTR + std::string(cel->name) + std::string("_surf.png");
        cel->surf_map->save_to_png(mapfname);
        if (cel->surf_map->has_bump_data())
        {
            mapfname = std::string("maps") + _FSSTR + std::string(cel->name) + std::string("_bump.png");
            cel->surf_map->save_to_png(mapfname, true);
        }
    }
    if (cel->cloud_map)
    {
        mapfname = std::string("maps") + _FSSTR + std::string(cel->name) + std::string("_clouds.png");
        cel->cloud_map->save_to_png(mapfname);
    }
    if (Map* night = cel->surface_night_map())
    {
        mapfname = std::string("maps") + _FSSTR + std::string(cel->name) + std::string("_night.png");
        night->save_to_png(mapfname);
    }
    if (cel->ring_map)
    {
        mapfname = std::string("maps") + _FSSTR + std::string(cel->name) + std::string("_ring.png");
        cel->ring_map->save_to_png(mapfname);
    }
    if (cel->ringx_map)
    {
        mapfname = std::string("maps") + _FSSTR + std::string(cel->name) + std::string("_ringx.png");
        cel->ringx_map->save_to_png(mapfname);
    }
}

namespace
{
#ifdef _WIN32
    namespace fs = std::filesystem;

    json file_stamp(const fs::path& path)
    {
        return {fs::file_size(path), fs::last_write_time(path).time_since_epoch().count()};
    }

    fs::path prepare_installed_workspace(const fs::path& source)
    {
        wchar_t local_app_data[MAX_PATH];
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE,
            nullptr, SHGFP_TYPE_CURRENT, local_app_data)))
        {
            throw std::runtime_error("Could not locate Local AppData.");
        }

        const fs::path workspace = fs::path(local_app_data) / "Alienorum";
        fs::create_directories(workspace);
        const HANDLE handle = CreateFileW((workspace / "installed-runtime.lock").c_str(),
            GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not open the setup lock.");
        const std::unique_ptr<void, decltype(&CloseHandle)> lock(handle, CloseHandle);
        OVERLAPPED region{};
        if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &region))
            throw std::runtime_error("Could not lock the local data folder for setup.");

        const fs::path state_path = workspace / "installed-runtime.json";
        json installed;
        {
            std::ifstream state(state_path);
            if (state) installed = json::parse(state, nullptr, false);
        }
        if (!installed.is_object()) installed = json::object();

        std::ifstream manifest(source / "installed-runtime.txt");
        if (!manifest) throw std::runtime_error("Could not open the installed data list.");
        const fs::path temporary = workspace / "installed-runtime.tmp";
        bool changed = false;
        for (std::string entry; std::getline(manifest, entry);)
        {
            if (entry.empty() || entry.front() == '#') continue;
            const fs::path relative = fs::u8path(entry);
            const fs::path bundled = source / relative;
            const fs::path local = workspace / relative;
            const json stamp = file_stamp(bundled);
            const auto previous = installed.find(entry);
            if (fs::exists(local))
            {
                if (previous != installed.end() && *previous == stamp) continue;

                // Refresh bundled catalogs on upgrade. Preserve edits to maps and other assets.
                if (*relative.begin() != "catalogs")
                {
                    const json current = file_stamp(local);
                    if (current != stamp && (previous == installed.end() || current != *previous)) continue;
                }
            }

            fs::create_directories(local.parent_path());
            if (fs::exists(temporary)) fs::permissions(temporary, fs::perms::owner_write, fs::perm_options::add);
            fs::copy_file(bundled, temporary, fs::copy_options::overwrite_existing);
            fs::permissions(temporary, fs::perms::owner_write, fs::perm_options::add);
            fs::last_write_time(temporary, fs::last_write_time(bundled));
            if (!MoveFileExW(temporary.c_str(), local.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                throw std::system_error(GetLastError(), std::system_category(), entry);
            installed[entry] = stamp;
            changed = true;
        }
        if (!manifest.eof()) throw std::runtime_error("Could not finish reading the installed data list.");
        if (changed && !publish_file(state_path, [&](std::ofstream& output)
            {
                output << installed.dump();
                return output.good();
            }))
        {
            throw std::runtime_error("Could not record the installed data files.");
        }
        return workspace;
    }
#endif
}

bool establish_project_root()
{
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;

    if (const char *home = SDL_getenv("ALIENORUM_HOME")) candidates.push_back(fs::u8path(home));
    if (char *base = SDL_GetBasePath())
    {
        const fs::path executable_dir = fs::u8path(base);
        SDL_free(base);
#ifdef _WIN32
        // The manifest identifies an installed copy. Source builds keep their project layout.
        if (candidates.empty() && fs::exists(executable_dir / "installed-runtime.txt"))
        {
            try
            {
                static const fs::path workspace = prepare_installed_workspace(executable_dir);
                fs::current_path(workspace);
                return true;
            }
            catch (const std::exception& error)
            {
                const std::string message = std::string("Could not prepare local Alienorum data.\n") + error.what();
                std::cerr << message << std::endl;
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Alienorum", message.c_str(), nullptr);
                return false;
            }
        }
#endif
        candidates.push_back(executable_dir);
    }
    candidates.push_back(fs::current_path());

    for (const fs::path &start : candidates)
    {
        std::error_code ec;
        fs::path dir = fs::weakly_canonical(start, ec);
        if (ec) continue;

        while (true)
        {
            if (fs::exists(dir / p, ec))
            {
                fs::current_path(dir, ec);
                return !ec;
            }
            if (dir == dir.parent_path()) break;
            dir = dir.parent_path();
        }
    }

    return false;
}

bool look_for_catalogs()
{
    catalogs_found = establish_project_root();

    radio_silence = radio_silence || !catalogs_found || std::filesystem::exists("nonet");

    if (!catalogs_found)
        std::cerr << "No star catalogs found. Ensure the catalogs folder exists, contains data, and that the files are readable." << endl;

    return catalogs_found;
}

bool save_universe(bool show_progress)
{
    return save_universe_as("default.univ", show_progress);
}

std::string default_universe_path()
{
    return file_exists("default.univ") || !file_exists("universe.json") ? "default.univ" : "universe.json";
}

bool save_universe_as(const std::string& path, bool show_progress)
{
    alienorum::CatalogLock lock(catalog_mutex);
    const bool background = path == "default.univ" && performance_enabled(94);
    const bool ok = Serialization::save_region_files(path, cels, true, background, show_progress);
    if (!ok) std::cerr << "FAILED to save universe file." << std::endl;
    else if (!background)
    {
        const auto source = std::filesystem::u8path(path).filename().u8string();
        for (int i = 0; i < ncelobjs; ++i)
        {
            auto* object = cels[i];
            if (object && object->user_added && !object->deleted && object->source_universe.empty())
                object->source_universe = source;
        }
    }
    return ok;
}

static bool import_universe(std::string universe_fname, std::string* error, UniverseLoadProgress* progress)
{
    if (error) error->clear();
    if (universe_fname.empty()) universe_fname = default_universe_path();
    Serialization::finish_file_saves();
    int i;
    if (file_exists(universe_fname.c_str()))
    {
        mtx.lock();
        loading_msg = "Loading Universe file...";
        mtx.unlock();
        if (Serialization::load_file(universe_fname, cels, MAX_CELOBJS, true, true, error, progress))
        {
            if (progress) progress->advance(94);
            {
                const std::lock_guard<std::mutex> lock(mtx);
                loading_msg = "Updating universe objects...";
            }
            CatalogReader::apply_local_catalog_metadata(cels);
            for (i=0; cels[i]; i++) if (cels[i]->home_world)
            {
                whereami = iamhome = i;
                mycenobj = cels[i]->cenobj;
            }
            ncelobjs = i;
            refresh_star_visibilities();
            if (progress) progress->advance(96);

            std::error_code json_error, catalog_error;
            const auto ftime_json = std::filesystem::last_write_time(universe_fname, json_error);
            const auto ftime_cat = std::filesystem::last_write_time("catalogs" _FILESLASH "star_orbits.dat", catalog_error);
            bool resave_json = false;
            if (!json_error && !catalog_error && ftime_cat > ftime_json)
            {
                CatalogReader cr;
                cr.read_star_orbits_dat(cels);
                resave_json = true;
            }
            set_center_objects();
            if (progress) progress->advance(98);
            if (resave_json) save_universe();
            refresh_star_visibilities();
            link_astorb_with_cels();
            if (progress) progress->advance(100);

            return true;
        }
        else
        {
            return false;
        }
    }
    else
    {
        if (error) *error = "Universe file not found: " + universe_fname;
        return false;
    }
}

bool load_universe(std::string universe_fname, std::string* error)
{
    return import_universe(std::move(universe_fname), error, nullptr);
}

namespace
{
    struct UniverseLoadResult
    {
        std::string path;
        std::string error;
    };

    std::optional<std::string> queued_universe;
    std::future<UniverseLoadResult> universe_load;
    UniverseLoadProgress universe_load_progress;
}

void queue_universe_load(std::string path)
{
    if (!queued_universe && !universe_load.valid()) queued_universe = std::move(path);
}

// Called before acquiring the catalog for the next display frame.
bool update_universe_load()
{
    if (queued_universe && load_completed.load() && !is_reloading.load() && !splash)
    {
        auto path = std::exchange(queued_universe, std::nullopt);
        universe_load_progress.reset();
        try
        {
            universe_load = std::async(std::launch::async, [path = std::move(*path)]()
            {
                UniverseLoadResult result;
                try
                {
                    wait_for_texture_tasks();
                    ExoConsGenerator::wait_for_generation();
                    if (save_tex_thread.joinable()) save_tex_thread.join();
                    if (batch_sat_thread.joinable()) batch_sat_thread.join();
                    const alienorum::CatalogLock lock(catalog_mutex);
                    if (!abort_load && import_universe(path, &result.error, &universe_load_progress))
                    {
                        result.path = std::filesystem::u8path(path).filename().u8string();
                    }
                    else if (result.error.empty())
                    {
                        result.error = "Universe load did not complete.";
                    }
                }
                catch (const std::exception& error)
                {
                    result.error = std::string("Could not load the universe. ") + error.what();
                }
                return result;
            });
            return true;
        }
        catch (const std::exception& error)
        {
            file_command_error = std::string("Could not start the universe loader. ") + error.what();
        }
    }
    if (!universe_load.valid()) return false;
    if (universe_load.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return true;
    auto result = universe_load.get();
    file_command_error = std::move(result.error);
    if (!result.path.empty())
    {
        load_univ = std::move(result.path);
        if (window) SDL_SetWindowTitle(window, (load_univ + " - Alienorum").c_str());
        return true;
    }
    return false;
}

int universe_load_percent()
{
    return universe_load_progress.percent();
}

void finish_universe_load()
{
    queued_universe.reset();
    if (universe_load.valid())
    {
        universe_load.wait();
        universe_load = {};
    }
}

// Shutdown checkpoint for the loading thread. The catalog readers below each run for anywhere
// from milliseconds to several seconds, so a quit request is honoured between them rather than
// part-way through one: abort latency is one catalog read, which is bounded and leaves `cels` in
// a consistent state for main() to tear down. This replaces the previous arrangement, in which
// the Escape handler nulled `cels` out from under this thread on purpose so that it would fault.
static bool load_aborted()
{
    if (!abort_load) return false;
    mtx.lock();
    loading_msg = "Stopping...";
    mtx.unlock();
    return true;
}

static void load_satellite_catalogs()
{
    SatSource::read_sources_json();
    const int count = sat_sources.size();
    std::vector<int> sources_sorted;
    for (int i = 0; i < count; ++i)
    {
        const int size = sources_sorted.size();
        bool inserted = false;
        for (int j = 0; j < size; ++j)
        {
            if (!sat_sources[i].is_supplemental
                || (sat_sources[sources_sorted[j]].is_supplemental
                    && sat_sources[sources_sorted[j]].data_age_hours() < sat_sources[i].data_age_hours()))
            {
                sources_sorted.insert(sources_sorted.begin() + j, i);
                inserted = true;
                break;
            }
        }
        if (!inserted) sources_sorted.push_back(i);
    }
    for (int source : sources_sorted)
    {
        if (abort_load) return;
        sat_sources[source].read_csv_data();
    }
}

void load_catalogs()
{
    int i, n;
    time_t began = time(NULL);
    bool have_astjson = false;

    cels[0] = nullptr;

    CatalogReader cr;
    if (load_aborted()) return;
    std::string ihcfn = cr.get_condensed_starcat_name();
    bool ihsc = false;
    bool star_orbits_applied = false;
    CatalogReader::condensed_star_orbits_loaded = false;
    refresh_gzip_file(ihcfn.c_str());
    if (file_exists(ihcfn.c_str()))
    {
        mtx.lock();
        loading_msg = std::string("Loading star catalog...");
        mtx.unlock();
        ihsc = cr.read_condensed_star_cat();
        if (load_aborted()) return;
        if (ihsc && !CatalogReader::condensed_star_orbits_loaded && !magnitude_test)
        {
            mtx.lock();
            loading_msg = "Baking star orbits into the star catalog...";
            mtx.unlock();
            cr.read_star_orbits_dat(cels);
            cr.read_stellar_rotation_catalog(cels);
            if (load_aborted()) return;
            restore_catalog_component_ids();
            star_orbits_applied = true;
            if (!cr.bake_condensed_star_orbits())
                std::cerr << "Could not save baked star orbits; continuing with the loaded data." << std::endl;
        }
    }
    else
    {
        // VERY IMPORTANT: When regenerating the in-house catalog, leave out the exoplanet load.
        // Reason being, some exoplanets orbit stars not in the in-house catalog, and we add those
        // stars after the catalog load. If we then allow the exoplanet stars into the in-house
        // catalog generation, bad things happen including field length overflows.
        noexo = true;
    }

    // TODO: Read data from more star catalogs.
    if (load_aborted()) return;
    cr.download_catalogs(ihsc);
    std::vector<std::string> cats = cr.find_catalogs("catalogs");

    n = cats.size();
    for (i=0; i<n; i++)
    {
        cout << "Found " << cats[i] << endl;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "Gliese")) have_Gliese = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "BSC")) have_BSC = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "Hipparcos")) have_HIP = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "Uranometria")) have_Uranio = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "WD")) have_WD = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "CCDM")) have_CCDM = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "SB9")) have_SB9 = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "astorb")) have_astorb = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "comets")) have_comets = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "RC3")) have_RC3 = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "UNGC")) have_UNGC = true;
        if (!strcmp(cats[i].c_str(), "catalogs" _FILESLASH "GCVS")) have_GCVS = true;
    }

    if (load_aborted()) return;
    if (have_Gliese && !ihsc)
    {
        mtx.lock();
        loading_msg = std::string("Loading Gliese catalog...");
        mtx.unlock();
        cout << "Reading Gliese catalog..." << endl << flush;
        int nGliese = cr.read_Gliese_catalog(cels, MAX_CELOBJS);
        cout << "Read " << nGliese << " objects." << endl << flush;
    }

    if (load_aborted()) return;
    mtx.lock();
    loading_msg = std::string("Loading solar system...");
    mtx.unlock();

    int npl = 0;
    cout << "Reading local planets..." << endl << flush;
    npl += cr.read_local_planets(cels, MAX_CELOBJS, cels[0]);
    num_planets += npl;
    for (i=0; cels[i]; i++) if (cels[i]->home_world)
    {
        whereami = iamhome = i;

    }
    cout << "Read " << npl << " objects." << endl << flush;

    std::string astjson = std::string("catalogs") + _FILESLASH + std::string("asteroids.json");
    have_astjson = file_exists(astjson.c_str());

    if (have_astjson)
    {
        fstream fs(astjson.c_str(), std::ios::in);
        Serialization::load_all(fs, cels, MAX_CELOBJS, false);
        fs.close();
    }
    else
    {
        if (load_aborted()) return;
        int nastorb = 0;
        if (have_astorb)
        {
            cout << "Reading astorb catalog..." << endl << flush;
            nastorb = cr.read_astorb_catalog(cels, MAX_CELOBJS);
            cout << "Read " << nastorb << " objects." << endl << flush;
            astorb_loaded.store(true);
            astorb_rows_loaded.store(astorb.size());
            astorb_load_progress.store(1.0f);
        }

        json asts;
        for (i=0; cels[i]; i++)
        {
            cel_obj_class cls = cels[i]->typeclass();
            if (cls != class_planet && cls != class_moon) continue;

            std::string key = std::string(cels[i]->name);
            const char* l = key.c_str();

            if (cls == class_planet) asts[l] = ((Planet*)cels[i])->to_json();
            if (cls == class_moon  ) asts[l] = ((Moon*  )cels[i])->to_json();
        }

        fstream fs(astjson.c_str(), std::ios::out);
        fs << asts.dump(4);
    }

    if (load_aborted()) return;
    if (have_comets)
    {
        cout << "Reading comet catalog..." << endl << flush;
        int ncomets = cr.read_comets_catalog(cels, MAX_CELOBJS);
        num_comets += ncomets;
        cout << "Read " << ncomets << " objects, " << comets.size() << " catalogued." << endl << flush;
    }

    if (load_aborted()) return;
    cout << "Reading local moons..." << endl << flush;
    npl = cr.read_local_planets(cels, MAX_CELOBJS, nullptr, cels[0]);
    num_planets += npl;
    for (i=0; cels[i]; i++) if (cels[i]->home_world) whereami = iamhome = i;
    cout << "Read " << npl << " objects." << endl << flush;

    if (load_aborted()) return;
    if (have_BSC && !ihsc)
    {
        mtx.lock();
        loading_msg = std::string("Loading Bright Star Catalog...");
        mtx.unlock();
        cout << "Reading Bright Star Catalog..." << endl << flush;
        int nBSC = cr.read_BrightStars_catalog(cels, MAX_CELOBJS);
        cout << "Read " << nBSC << " objects." << endl << flush;
    }
    Gliese_doubles_fix();
    if (load_aborted()) return;
    if (have_HIP && !ihsc && !magnitude_test)
    {
        mtx.lock();
        loading_msg = std::string("Loading Hipparcos Catalog...");
        mtx.unlock();
        cout << "Reading Hipparcos catalog..." << endl << flush;
        int nHIP = cr.read_Hipparcos_catalog(cels, MAX_CELOBJS);
        cout << "Read " << nHIP << " objects." << endl << flush;
        Gliese_doubles_fix();
    }
    if (load_aborted()) return;
    if (have_GCVS)
    {
        mtx.lock();
        loading_msg = std::string("Loading GCVS Catalog...");
        mtx.unlock();
        cout << "Reading GCVS catalog..." << endl << flush;
        int nGCVS = cr.read_GCVS_catalog(cels);
        cout << "Read " << nGCVS << " objects." << endl << flush;
        Gliese_doubles_fix();
    }
    if (load_aborted()) return;
    if (have_Uranio && !ihsc)
    {
        mtx.lock();
        loading_msg = std::string("Loading Uranometria Catalog...");
        mtx.unlock();
        cout << "Reading Uranometria catalog..." << endl << flush;
        int nUra = cr.read_Uranometria_catalog(cels, MAX_CELOBJS);
        cout << "Read " << nUra << " objects." << endl << flush;
    }

    if (load_aborted()) return;
    mtx.lock();
    loading_msg = std::string("Naming stars...");
    mtx.unlock();
    if (!ihsc)
    {
        rename_all_from_Bayer_Flamsteed();
        cr.read_starname_dat(cels);
    }

    if (load_aborted()) return;
    if (!magnitude_test)                    // If magnitude test, cut out all the slow loading stuff and streamline.
    {
        #if _USE_CCDM
        // Companion links, positions, and orbital elements are restored from the in-house catalog.
        if (have_CCDM && !ihsc)
        {
            mtx.lock();
            loading_msg = std::string("Loading Catalogue of the Components of Double and Multiple Stars...");
            mtx.unlock();
            cout << "Reading CCDM catalog..." << endl << flush;
            int nCCDM = cr.read_CCDM_catalog(cels, MAX_CELOBJS);
            cout << "Read " << nCCDM << " objects." << endl << flush;
        }
        #endif

        if (have_SB9 && !ihsc)
        {
            mtx.lock();
            loading_msg = std::string("Loading Stellar Binaries Catalog...");
            mtx.unlock();
            cout << "Reading SB9 catalog..." << endl << flush;
            int nSB9 = cr.read_SB9_catalog(cels, MAX_CELOBJS);
            cout << "Read " << nSB9 << " objects." << endl << flush;
        }

        for (i=0; cels[i]; i++)
        {
            if (cels[i]->deleted) continue;
            if (cels[i]->type == star) num_stars++;
            if (!cels[i]->cenobj) cels[i]->cenobj = cels[i];
        }
    }

    if (!ihsc)
    {
        mtx.lock();
        loading_msg = std::string("Naming stars...");
        mtx.unlock();
        // rename_all_from_Bayer_Flamsteed();
        cr.read_starname_dat(cels);
    }

    // Refresh current official names and aliases even when stellar properties came from the baked catalog.
    if (ihsc) cr.read_starname_dat(cels);

    // Galaxies. The UNGC goes first: its distances are measured rather than inferred from
    // velocity, and read_RC3_catalog() skips whatever it has already placed.
    if (load_aborted()) return;
    if (have_UNGC && !magnitude_test)
    {
        mtx.lock();
        loading_msg = std::string("Loading nearby galaxies...");
        mtx.unlock();
        cout << "Reading UNGC catalog..." << endl << flush;
        int nUNGC = cr.read_UNGC_catalog(cels, MAX_CELOBJS);
        cout << "Read " << nUNGC << " objects." << endl << flush;
    }
    if (load_aborted()) return;
    if (have_RC3 && !magnitude_test)
    {
        mtx.lock();
        loading_msg = std::string("Loading bright galaxies...");
        mtx.unlock();
        cout << "Reading RC3 catalog..." << endl << flush;
        int nRC3 = cr.read_RC3_catalog(cels, MAX_CELOBJS);
        cout << "Read " << nRC3 << " objects." << endl << flush;
    }

    // Because of system inclinations, we will die unless we read star orbits before reading exoplanets.
    // At the same time, there are stars in the star_orbits file that we don't have until we load exoplanets!
    // What to do, oh what to do...
    if (load_aborted()) return;
    const int first_supplement_star = ncelobjs;
    const auto nearby_brown_dwarfs = condensed_brown_dwarfs_loaded ? 0u : load_brown_dwarf_supplement();
    std::cout << "Added " << nearby_brown_dwarfs << " objects from the nearby substellar census." << std::endl;
    if (!magnitude_test) finalize_brown_catalog();
    std::future<void> satellite_data;
    if (!magnitude_test && !nosats)
    {
        // Satellite records are independent of star and planet imports.
        satellite_data = std::async(std::launch::async, load_satellite_catalogs);
    }
    if (!noexo) cr.load_exoplanets_from_tap(true);              // How about first we load exostars then fill them in with star orbits?

    mtx.lock();
    loading_msg = std::string("Orbiting stars...");
    mtx.unlock();
    if (!magnitude_test)
    {
        if (CatalogReader::condensed_star_orbits_loaded || star_orbits_applied)
        {
            if (ncelobjs > first_supplement_star) cr.read_star_orbits_dat(cels, first_supplement_star);
        }
        else cr.read_star_orbits_dat(cels);
    }
    else splash = false;

    if (!ihsc && !magnitude_test)
    {
        cout << "Applied " << cr.read_stellar_rotation_catalog(cels) << " stellar rotation periods." << endl;
        cr.read_stellar_exonames();
    }

    if (load_aborted()) return;
    if (!noexo)
    {
        cout << "Reading exoplanets..." << endl << flush;
        const ScopedDeferredPlanetEnvironments defer_environments;
        int nexo = cr.load_exoplanets_from_tap();
        if (!nexo) nexo = cr.read_exoplanets_catalog(cels, MAX_CELOBJS);
        if (nexo) have_exo = true;
        num_planets += nexo;
        cout << "Read " << nexo << " objects." << endl << flush;
    }

    if (magnitude_test)
    {
        for (i=0; i<290; i++)
        {
            double magnitude = -1.0 + 0.1 * i;
            Star* s = new Star();
            strcpy(s->name, ((std::string)"Test "+std::to_string(magnitude)).c_str());
            s->namelen = strlen(s->name);
            s->right_ascension = fiftyseventh * i;
            s->declination = -2.59 * fiftyseventh;
            s->apparent_magnitude = s->absolute_magnitude = magnitude;
            s->distance = parsec*10;
            s->proper_motion_decl = s->proper_motion_RA = s->radial_velocity = 0;
            s->BV_color = 0.5;
            s->epoch = J2000;
            s->update_location(simnow);
            append_cel(s);
        }
    }
    else if (!nosats)
    {
        mtx.lock();
        loading_msg = std::string("Loading satellite data...");
        mtx.unlock();
        cout << loading_msg << endl << flush;
        satellite_data.get();
        if (load_aborted()) return;
    }

    if (load_univ.size())
    {
        if (load_universe(load_univ)) SDL_SetWindowTitle(window, (load_univ + std::string(" - Alienorum")).c_str());
    }

    set_center_objects();
    refresh_star_visibilities();

    time_t finished = time(NULL);
    std::string elapsed = elapsed_time(began, finished);
    std::cout << "Loaded data in " << elapsed << std::endl;
}

static void parse_cons_lines_file(const char* filename, int& l, std::string& vantage_name)
{
    FILE* fp = fopen(filename, "rb");
    if (fp)
    {
        char buffer[65536];
        while (fgets(buffer, 65532, fp))
        {
            char* newline = strchr(buffer, '\n');
            if (newline)
            {
                *newline = 0;
            }
            newline = strchr(buffer, '\r');
            if (newline)
            {
                *newline = 0;
            }
            if (*buffer == ':')
            {
                vantage_name = trim(&buffer[1]);
            }
            if (*buffer == '~')
            {
                char* name2 = strchr(buffer, ',');
                if (!name2)
                {
                    continue;
                }
                *name2 = 0;
                name2++;
                while (*name2 == ' ')
                {
                    *name2 = 0;
                    name2++;
                }
                char* name3 = strchr(name2, ',');
                if (name3)
                {
                    *name3 = 0;
                    name3++;
                    while (*name3 == ' ')
                    {
                        *name3 = 0;
                        name3++;
                    }
                }
                if (strlen(name2))
                {
                    Constellation c;
                    c.name = name2;
                    c.abbrev = &buffer[1];
                    if (name3 && strlen(name3))
                    {
                        c.genitive = name3;
                    }
                    c.vantage_name = vantage_name;
                    c.vantage_resolved = false;
                    constellations.push_back(c);
                    num_reg_cons++;
                    l++;
                }
            }
            else if (l >= 0)
            {
                char *name1 = buffer, *name2, *name3;
                name2 = strchr(name1, ',');
                if (!name2)
                {
                    goto _no_more_names;
                }
                *name2 = 0;
                name2++;
                while (*name2 == ' ')
                {
                    *name2 = 0;
                    name2++;
                }

                do
                {
                    name3 = nullptr;
                    if (strlen(name2))
                    {
                        name3 = strchr(name2, ',');
                        if (name3)
                        {
                            *name3 = 0;
                            name3++;
                            while (*name3 == ' ')
                            {
                                *name3 = 0;
                                name3++;
                            }
                        }
                        ConsLine cl;
                        cl.starnamea = name1;
                        cl.starnameb = trim(name2);
                        constellations[l].lines.push_back(cl);
                    }

                    name1 = name2;
                    name2 = name3;
                }
                while (name3);
            }

            _no_more_names:
            ;
        }
        fclose(fp);
    }
}

void read_cons_lines()
{
    int l = (int)constellations.size() - 1;
    std::string vantage_name;
    parse_cons_lines_file("consline.dat", l, vantage_name);
    parse_cons_lines_file("exocons.dat", l, vantage_name);
}

void cache_cons_lines()
{
    int ncons = constellations.size();
    std::unordered_map<std::string, int> resolved_cache;
    resolved_cache.reserve(1024);
    std::optional<ExactStarSearchIndex> endpoint_index;

    for (int i = 0; i < ncons; i++)
    {
        if (!constellations[i].vantage_resolved)
        {
            if (is_reference_vantage(constellations[i].vantage_name))
            {
                constellations[i].vantage = (cels && cels[0]) ? cels[0]->location : Point(0, 0, 0);
                constellations[i].vantage_resolved = true;
            }
            else
            {
                int sidx = find_object(constellations[i].vantage_name.c_str(), true);
                if (sidx >= 0 && cels && cels[sidx])
                {
                    constellations[i].vantage = cels[sidx]->location;
                    constellations[i].vantage_resolved = true;
                }
            }
        }

        mtx.lock();
        loading_msg = std::string("Assigning ") + constellations[i].name + std::string("...");
        mtx.unlock();

        std::unordered_map<std::string_view, int> cons_stars;
        if (constellation_index.count(constellations[i].abbrev))
        {
            const auto& cstars = constellation_index[constellations[i].abbrev];
            cons_stars.reserve(cstars.size() * 2);
            for (CelestialObject* co : cstars)
            {
                Star* s = (Star*)co;
                if (s->Bayer[0])
                {
                    cons_stars.emplace(s->Bayer, s->seqno);
                }
                if (s->Flamsteed[0])
                {
                    cons_stars.emplace(s->Flamsteed, s->seqno);
                }
                if (s->name[0])
                {
                    cons_stars.emplace(s->name, s->seqno);
                }
            }
        }

        auto resolve_endpoint = [&](const std::string& starname) -> int
        {
            auto it_cached = resolved_cache.find(starname);
            if (it_cached != resolved_cache.end())
            {
                return it_cached->second;
            }

            auto it_local = cons_stars.find(starname);
            if (it_local != cons_stars.end())
            {
                resolved_cache.emplace(starname, it_local->second);
                return it_local->second;
            }

            // Constellation endpoints are identifiers; a similar name is a different star.
            // Explicitly named endpoints are independent of the display magnitude limit.
            if (!endpoint_index) endpoint_index.emplace();
            int found = find_object(starname.c_str(), true, 9e29, 1, &*endpoint_index);
            resolved_cache.emplace(starname, found);
            return found;
        };

        int nln = constellations[i].lines.size();
        for (int l = 0; l < nln; l++)
        {
            constellations[i].lines[l].a = nullptr;
            constellations[i].lines[l].b = nullptr;
            int founda = resolve_endpoint(constellations[i].lines[l].starnamea);
            int foundb = resolve_endpoint(constellations[i].lines[l].starnameb);

            if (founda < 0)
            {
                std::cerr << "Warning: Failed to identify " << constellations[i].lines[l].starnamea << " for constellation lines." << std::endl;
            }
            if (foundb < 0)
            {
                std::cerr << "Warning: Failed to identify " << constellations[i].lines[l].starnameb << " for constellation lines." << std::endl;
            }

            if (founda >= 0)
            {
                constellations[i].lines[l].a = (Star*)cels[founda];
                ((Star*)cels[founda])->make_universally_visible();
            }
            if (foundb >= 0)
            {
                constellations[i].lines[l].b = (Star*)cels[foundb];
                ((Star*)cels[foundb])->make_universally_visible();
            }
        }
    }
}

static void reload_constellation_lines()
{
    cons4lbl = nullptr;
    std::vector<Constellation> prior;
    prior.swap(constellations);
    const int prior_file_count = num_reg_cons;
    num_reg_cons = 0;
    try
    {
        CatalogReader reader;
        read_cons_lines();
        reader.read_cons_boundaries();
        cache_cons_lines();
        // Generated entries already point to live stars and use a cached vantage.
        const auto generated = prior.begin() + std::clamp(prior_file_count, 0, static_cast<int>(prior.size()));
        const auto file_count = constellations.size();
        constellations.reserve(file_count + (prior.end() - generated));
        for (auto entry = generated; entry != prior.end(); ++entry)
        {
            const bool saved = std::any_of(constellations.begin(), constellations.begin() + file_count,
                [&](const Constellation& file_entry)
                {
                    return file_entry.abbrev == entry->abbrev
                        && (file_entry.vantage_name == entry->vantage_name
                            || (file_entry.vantage_resolved && entry->vantage_resolved
                                && file_entry.vantage.distance_to(entry->vantage) < light_year * EXOCONS_SAME_VANTAGE_DIST_LY));
                });
            if (!saved) constellations.push_back(std::move(*entry));
        }
    }
    catch (...)
    {
        constellations.swap(prior);
        num_reg_cons = prior_file_count;
        throw;
    }
}

void add_batch_satellites(std::vector<std::string> listlines)
{
    BatchSatTicket ticket;
    int i;
    for (i=0; cels[i]; i++);               // get count
    ncelobjs = i;
    char buffer[1024];

    int m = listlines.size();
    sats_added = sat_errors = 0;
    for (int n=0; n<m; n++)
    {
        mtx.lock();
        Satellite *sat = new Satellite();
        if (!append_cel(sat))
        {
            // Array full. Nothing later in the list will fit either, so stop rather than
            // allocating and discarding one object per remaining row.
            delete sat;
            sat_errors++;
            mtx.unlock();
            break;
        }

        if (static_cast<size_t>(n) < listlines.size()) strcpy(buffer, listlines[n].c_str());
        char *hashmarks = strstr(buffer, "##");
        i = hashmarks ? atoi(&hashmarks[2]) : 0;

        if (SatSource::populate(sat, i, 24))
        {
            sats_added++;
        }
        else
        {
            ncelobjs--;
            cels[ncelobjs] = 0;
            sat_errors++;
        }
        mtx.unlock();
    }
}

void load_stuff()
{
    mtx.lock();
    loading_msg = "Reading spectral types...";
    mtx.unlock();
    Star::load_main_seq_dat();

    std::vector<std::string> lfaves;
    use_imperial_units = false;
    fstream fs("user.json", std::ios::in);
    if (fs)
    {
        viewer_locale = "";
        json j;
        fs >> j;
        if (j.contains("ShowSkyWorldsOnPlanetfall") && j.at("ShowSkyWorldsOnPlanetfall").is_boolean())
            sky_worlds_on_planetfall = j.at("ShowSkyWorldsOnPlanetfall").get<bool>();
        double dbl;
        // if (!noexo) try { j.at("ExosOnDemand").get_to(noexo); } catch(...) { noexo = true; }
        try { j.at("Latitude").get_to(dbl); viewer_lat = viewer_home_lat = dbl * fiftyseventh; } catch(...) { ; }
        try { j.at("Longitude").get_to(dbl); viewer_lon = viewer_home_lon = dbl * fiftyseventh; } catch(...) { ; }
        try { j.at("Timezone").get_to(dbl); viewer_tz = viewer_home_tz = dbl * 60; } catch(...) { ; }
        try { j.at("Theme").get_to(viewer_theme); } catch(...) { ; }
        try { j.at( (std::string("Theme") + std::to_string(wkday)).c_str() ).get_to(viewer_theme); } catch(...) { ; }
        try { j.at("StarPoint").get_to(npointedstar); } catch(...) { ; }
        try { j.at("Gamma").get_to(viewer_gamma); global_gamma = viewer_gamma; } catch(...) { ; }
        const auto imperial = j.find("UseImperialUnits");
        if (imperial != j.end() && imperial->is_boolean()) imperial->get_to(use_imperial_units);
        try
        {
            double eye_cm = 175.26;
            if (j.contains("EyeHeight"))
            {
                j.at("EyeHeight").get_to(eye_cm);
            }
            else if (j.contains("StandingHeight"))
            {
                j.at("StandingHeight").get_to(eye_cm);
            }
            else if (j.contains("ViewerHeight"))
            {
                j.at("ViewerHeight").get_to(eye_cm);
            }
            if (eye_cm > 0.0)
            {
                viewer_eye_height = eye_cm * 0.01;
            }
        }
        catch (...)
        {
            ;
        }

        try { j.at("FaveStars").get_to(lfaves); } catch (...) {;}
        try { j.at("PlayRiseSetSounds").get_to(play_rise_set_sound); } catch (...) {;}

        try
        {
            j.at("RiseSound").get_to(rise_sound_path);
        }
        catch (...)
        {
            try
            {
                j.at("RiseSoundPath").get_to(rise_sound_path);
            }
            catch (...)
            {
                ;
            }
        }

        try
        {
            j.at("SetSound").get_to(set_sound_path);
        }
        catch (...)
        {
            try
            {
                j.at("SetSoundPath").get_to(set_sound_path);
            }
            catch (...)
            {
                ;
            }
        }

        fs.close();
    }
    else
    {
        viewer_lat = 32.5425   * fiftyseventh;              // Babylon, site of some of the earliest attested astronomical knowledge.
        viewer_lon = 44.421111 * fiftyseventh;
    }

    if (load_aborted()) return;
    mtx.lock();
    loading_msg = "Reading constellations...";
    mtx.unlock();
    read_cons_lines();

    if (load_aborted()) return;
    mtx.lock();
    loading_msg = "Loading star data...";
    mtx.unlock();
    load_catalogs();

    // load_catalogs() returns early on abort, so cels[0] may not exist -- everything below here
    // assumes the Sun is loaded (see the bv_correction line, which reads cels[0] directly).
    if (load_aborted() || !cels[0])
    {
        return;
    }

    mtx.lock();
    loading_msg = "Reading constellation boundaries...";
    mtx.unlock();
    CatalogReader cr;
    cr.read_cons_boundaries();

    std::string ihcfn = cr.get_condensed_starcat_name();
    if (!file_exists(ihcfn.c_str()))
    {
        mtx.lock();
        loading_msg = "Applying Gaia astrometry & distances...";
        mtx.unlock();
        cr.apply_gaia_astrometry(cels);
    }

    mtx.lock();
    loading_msg = "Auditing main sequence stars...";
    mtx.unlock();
    Star::audit_and_correct_main_sequence_stars(cels);

    if (have_WD && !file_exists(ihcfn.c_str()) && !magnitude_test)
    {
        mtx.lock();
        loading_msg = "Loading White Dwarfs Catalog...";
        mtx.unlock();
        cr.read_WD_catalog(cels, MAX_CELOBJS, true);
    }

    associate_wd_color_identifiers(cels);
    if (!file_exists(ihcfn.c_str()))
    {
        const int pastel_stars = cr.apply_pastel_temperatures(cels);
        if (pastel_stars) std::cout << "Applied PASTEL temperatures to " << pastel_stars << " stars.\n";
    }

    for (const std::string& favename : lfaves)
    {
        int i = find_object(favename.c_str(), true);
        if (i >= 0 && cels[i]->typeclass() == class_star)
        {
            favestars.push_back((Star*)cels[i]);
            ((Star*)cels[i])->is_faved = true;
        }
    }

    mtx.lock();
    loading_msg = "Assigning constellations...";
    mtx.unlock();
    cache_cons_lines();
    if (!file_exists(ihcfn.c_str()))
    {
        mtx.lock();
        loading_msg = "Loading stellar chemistry sources...";
        mtx.unlock();
        cr.prepare_stellar_chemistry();
        if (load_aborted()) return;
        for (int i = 0; cels[i]; ++i)
            if (cels[i]->typeclass() == class_star) cr.apply_stellar_abundances(static_cast<Star*>(cels[i]));
        // Gaia and the stellar audit can change luminosities after the initial orbit linking.
        // Reconcile companion photometry at the adopted system distance before saving the cache.
        set_center_objects();
        cr.write_condensed_star_cat({});
    }

    bv_correction = log(blackbody_flux(sun_temp, V_band) / blackbody_flux(sun_temp, B_band)) * invlogmagnbase - cels[0]->BV_color;
    std::cout << "B-V correction: " << bv_correction << std::endl;

    // Galaxies were given BV_color = -bv_correction while it was being read in load_catalogs(),
    // above, before this correction was known -- which left them stamped with 0 instead of the
    // value that actually cancels it out. Fix them up now that bv_correction is final, or they
    // render with whatever tint bv_correction happens to be rather than the intended neutral
    // white/gray.
    for (int i=0; cels[i]; i++)
        if (cels[i]->type == galaxy) cels[i]->BV_color = -bv_correction;

    if (load_aborted()) return;
    if (firstrun && !publish_file(".startup-complete", [](std::ofstream& output)
        {
            output << "Alienorum\n";
            return output.good();
        }))
    {
        std::cerr << "Could not record the completed startup." << std::endl;
    }

    mtx.lock();
    loading_msg = "Done!";
    splash = false;
    load_completed = true;
    mtx.unlock();
}

void reload_stuff()
{
    struct ReloadGuard
    {
        ~ReloadGuard()
        {
            mtx.lock();
            splash = false;
            mtx.unlock();
            is_reloading = false;
        }
    } guard;

    try
    {
        if (abort_load)
        {
            return;
        }
        mtx.lock();
        loading_msg = "Refreshing spectral types...";
        mtx.unlock();
        ExoConsGenerator::wait_for_generation();
        Star::load_main_seq_dat();

        is_a_locale_under_cursor = nullptr;
        selected_locale = nullptr;

        CatalogReader cr;

        if (abort_load)
        {
            return;
        }
        mtx.lock();
        loading_msg = "Refreshing constellations...";
        mtx.unlock();
        reload_constellation_lines();

        if (abort_load)
        {
            return;
        }
        mtx.lock();
        loading_msg = "Refreshing star orbits...";
        mtx.unlock();
        cr.read_star_orbits_dat(cels);

        int i;
        for (i=0; cels[i]; i++)
        {
            delete[] cels[i]->locales;
            cels[i]->locales = nullptr;
            cels[i]->nlocales = 0;
            cels[i]->locales_loaded = false;
        }

        mtx.lock();
        loading_msg = "Done!";
        mtx.unlock();
        link_astorb_with_cels();
    }
    catch (const std::exception& e)
    {
        std::cerr << "Exception in reload_stuff: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "Unknown exception in reload_stuff." << std::endl;
    }
}

bool save_user_json()
{
    try
    {
        json j = json::object();
        {
            std::ifstream input("user.json");
            if (input) input >> j;
        }

        j["Latitude"] = viewer_lat * fiftyseven;
        j["Longitude"] = viewer_lon * fiftyseven;
        j["Timezone"] = (int)(viewer_home_tz / 60);
        j["Theme"] = themes[themes_selected_idx];
        j["Gamma"] = global_gamma;
        j["UseImperialUnits"] = use_imperial_units;
        j["EyeHeight"] = viewer_eye_height * 100.0;
        j["ShowSkyWorldsOnPlanetfall"] = sky_worlds_on_planetfall;

        std::vector<std::string> favenames;
        for (const Star *s : favestars) if (!s->user_added) favenames.push_back(s->name);
        j["FaveStars"] = favenames;

        j["PlayRiseSetSounds"] = play_rise_set_sound;
        if (!rise_sound_path.empty())
        {
            j["RiseSound"] = rise_sound_path;
        }
        if (!set_sound_path.empty())
        {
            j["SetSound"] = set_sound_path;
        }

        return publish_file("user.json", [&](std::ofstream& output)
        {
            output << j.dump(4);
            return output.good();
        });
    }
    catch (...)
    {
        return false;
    }
}

bool save_sky_worlds_preference()
{
    try
    {
        json settings = json::object();
        std::ifstream input("user.json");
        if (input) input >> settings;
        input.close();
        settings["ShowSkyWorldsOnPlanetfall"] = sky_worlds_on_planetfall;
        return publish_file("user.json", [&](std::ostream& output)
        {
            output << settings.dump(4);
            return output.good();
        });
    }
    catch (const std::exception&)
    {
        return false;
    }
}

namespace
{
    const std::pair<const char*, bool*> scene_flags[] =
    {
        {"grid", &show_grid}, {"constellations", &show_consln}, {"local_constellations", &show_xonsm},
        {"labels", &show_labels}, {"orbits", &show_orbits}, {"local_labels", &lbl_localsys},
        {"satellites", &show_sats}, {"axes", &show_axes}, {"local_system", &show_localsys},
        {"galaxy_labels", &label_galaxies}, {"galaxy_band", &show_galaxy_band},
        {"debris_disks", &show_debris_disks},
        {"terrain", &show_terrain}, {"clouds", &show_clouds}, {"dynamic_ice", &dynamic_surface_ice},
        {"short_labels", &shortnames}, {"favorite_labels", &label_favestars},
        {"actual_constellations", &draw_actual_conslines},
        {"white_background", &whtbkgd}, {"red_light", &redlight_mode}, {"earth_up", &satview_upsidedown},
        {"local_timestep", &local_tmstep}, {"tentative_exoplanets", &show_tentative_exoplanets},
        {"status_panel", &statuswnd}, {"info_panel", &objinfwnd}, {"system_explorer", &explorer},
        {"stellar_neighborhood", &neighborhood}, {"favorite_stars", &show_favestars},
        {"imperial_units", &use_imperial_units}
    };
    const std::pair<const char*, double*> scene_values[] =
    {
        {"azimuth", &azimuth}, {"altitude", &altitude}, {"zoom", &zoom},
        {"system_yaw", &system_view_yaw}, {"system_pitch", &system_view_pitch}, {"map_scale", &sclk_scale},
        {"latitude", &viewer_lat}, {"longitude", &viewer_lon}, {"timezone", &viewer_tz},
        {"eye_height", &viewer_eye_height}, {"brightness", &global_brightness}, {"sky_brightness", &sky_brightness}, {"gamma", &global_gamma},
        {"apparent_label_limit", &appmagn_lblcut}, {"absolute_label_limit", &absmagn_lblcut},
        {"label_distance", &distance_lblcut}, {"local_label_mass", &lbllsys_mass_lim},
        {"neighborhood_radius", &neighb_rthresh}
    };

    json scene_reference(int index)
    {
        if (index < 0 || index >= ncelobjs || !cels[index] || cels[index]->deleted) return nullptr;
        const CelestialObject& object = *cels[index];
        json ref = {{"name", object.name}, {"origname", object.origname}, {"class", int(object.typeclass())}};
        if (!object.source_universe.empty()) ref["universe"] = object.source_universe;
        if (object.orbit)
        {
            const auto* parent = object.orbit->center;
            ref["orbit_center"] = parent ? std::string(parent->name) : object.orbit->center_name;
            if (parent && !parent->origname.empty()) ref["orbit_center_origname"] = parent->origname;
            if (std::isfinite(object.orbit->period) && object.orbit->period > 0)
                ref["orbit_period"] = object.orbit->period;
        }
        return ref;
    }

    double scene_number(const json& value)
    {
        if (!value.is_number()) throw std::runtime_error("Expected a scene number.");
        const double number = value.get<double>();
        if (!std::isfinite(number)) throw std::runtime_error("Nonfinite scene number.");
        return number;
    }

    int scene_integer(const json& value, int low, int high)
    {
        if (!value.is_number_integer()) throw std::runtime_error("Expected a scene integer.");
        const double number = scene_number(value);
        if (number < low || number > high) throw std::runtime_error("Scene integer out of range.");
        return value.get<int>();
    }

    int resolve_scene_reference(const json& ref)
    {
        if (ref.is_null()) return -1;
        const auto name = ref.at("name").get<std::string>();
        const auto original = ref.at("origname").get<std::string>();
        const auto parent = ref.value("orbit_center", std::string());
        const auto parent_original = ref.value("orbit_center_origname", std::string());
        const auto source = ref.value("universe", std::string());
        const int cls = scene_integer(ref.at("class"), 0, class_unknown);
        const double period = ref.contains("orbit_period") ? scene_number(ref.at("orbit_period")) : 0;
        if (name.empty() || period < 0) throw std::runtime_error("Invalid scene object reference.");

        std::vector<int> exact, fallback;
        const auto matches_period = [&](int index)
        {
            const auto* orbit = cels[index]->orbit;
            return !period || (orbit && std::abs(orbit->period - period) <= std::max(1.0, period * 0.01));
        };
        for (int i = 0; i < ncelobjs; ++i)
        {
            const auto* object = cels[i];
            if (!object || object->deleted || object->typeclass() != cls) continue;
            if (!parent.empty() || !parent_original.empty())
            {
                if (!object->orbit) continue;
                const auto* current = object->orbit->center;
                const auto matches_parent = [&](const std::string& key)
                {
                    return !key.empty() && (key == object->orbit->center_name || key == object->origcenname
                        || (current && (key == current->name || key == current->origname)));
                };
                if (!matches_parent(parent) && !matches_parent(parent_original)) continue;
            }
            if (name == object->name) exact.push_back(i);
            if (matches_period(i) && ((!original.empty() && (original == object->origname || original == object->name))
                || name == object->origname))
            {
                fallback.push_back(i);
            }
        }
        auto& matches = exact.empty() ? fallback : exact;
        const auto prefer = [&](auto matches_field)
        {
            if (matches.size() < 2 || std::none_of(matches.begin(), matches.end(), matches_field)) return;
            matches.erase(std::remove_if(matches.begin(), matches.end(),
                [&](int index) { return !matches_field(index); }), matches.end());
        };
        if (!original.empty()) prefer([&](int index) { return cels[index]->origname == original; });
        prefer(matches_period);
        if (!source.empty()) prefer([&](int index) { return cels[index]->source_universe == source; });
        if (matches.size() == 1) return matches.front();

        std::string description = name;
        if (!source.empty()) description += " (universe " + source + ")";
        throw std::runtime_error((matches.empty() ? "Could not find " : "More than one object matches ") + description + ".");
    }

    Point scene_point(const json& value)
    {
        return Point(scene_number(value.at("x")), scene_number(value.at("y")), scene_number(value.at("z")));
    }

    Rotation scene_rotation(const json& value)
    {
        Rotation rotation;
        rotation.v = scene_point(value.at("v"));
        rotation.a = scene_number(value.at("a")) * fiftyseventh;
        return rotation;
    }
}

bool save_scene(const std::string& path, std::string& error)
{
    error.clear();
    try
    {
        json document =
        {
            {"type", "scene"}, {"version", 1}, {"jd", JDnow}, {"location", here.to_json()},
            {"observer", scene_reference(whereami)}, {"selection", scene_reference(selected)},
            {"tracking", scene_reference(trackidx)}, {"system_center", scene_reference(mycenobj ? mycenobj->seqno : -1)},
            {"view_mode", int(view_mode)}, {"viewer_plane", int(vplane_mode)},
            {"locale", viewer_locale}, {"dst", int(viewer_dst)}, {"style", viewer_theme},
            {"label_mode", cbolbls_selected_idx}, {"planet_label_limit", planets_lblcut}
        };
        for (const auto& [name, value] : scene_flags) document["visibility"][name] = *value;
        for (const auto& [name, value] : scene_values) document["view"][name] = *value;
        if (publish_file(std::filesystem::u8path(path), [&](std::ostream& output)
        {
            output << document.dump(2) << '\n';
            return output.good();
        })) return true;
        error = "Could not write the scene.";
    }
    catch (const std::exception& e)
    {
        error = e.what();
    }
    return false;
}

bool open_scene(const std::string& path, std::string& error)
{
    error.clear();
    try
    {
        std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
        if (!input) throw std::runtime_error("Could not read the scene.");
        const json document = json::parse(input);
        const auto type = document.is_object() ? document.value("type", std::string()) : std::string();
        if (type == "catalog" || document.is_array() || document.contains("$stellar_catalog")
            || (document.contains("systems") && document.at("systems").is_array()))
            throw std::runtime_error("This file is a catalog. Choose an Alienorum scene.");
        const bool legacy_universe = document.is_object() && std::any_of(document.begin(), document.end(),
            [](const json& entry) { return entry.contains("!name") && entry.contains("typeclass"); });
        if (document.contains("$universe") || document.contains("$region") || document.contains("o") || legacy_universe)
            throw std::runtime_error("This file belongs to a universe. Choose an Alienorum scene.");
        if (type != "scene") throw std::runtime_error("This file has no Alienorum scene header.");
        if (scene_integer(document.at("version"), 0, INT_MAX) != 1)
            throw std::runtime_error("This scene file uses an unsupported version.");

        const auto mode = static_cast<ViewMode>(scene_integer(document.at("view_mode"), vm_spaceship, vm_model));
        const auto plane = static_cast<ViewerPlaneMode>(scene_integer(document.at("viewer_plane"), 0, NUM_VPLANES - 1));
        const auto dst = static_cast<DST_Rule>(scene_integer(document.at("dst"), dst_none, dst_nz));
        const auto locale = document.at("locale").get<std::string>();
        const auto theme = document.at("style").get<std::string>();
        const auto label_mode = scene_integer(document.at("label_mode"), 0, nlbltyp - 1);
        const auto planet_limit = scene_integer(document.at("planet_label_limit"), 0, INT_MAX);
        const double jd = scene_number(document.at("jd"));
        const double seconds = (jd - J2000) * oneday + J2000_TIME_T;
        if (!std::isfinite(seconds) || seconds <= double(std::numeric_limits<std::time_t>::lowest())
            || seconds >= double(std::numeric_limits<std::time_t>::max()))
            throw std::runtime_error("The scene time is out of range.");
        const auto& location = document.at("location");
        CelestialLocation position;
        position.galactic_center = scene_point(location.at("galactic_center"));
        position.system_center = scene_point(location.at("system_center"));
        position.local_position = scene_point(location.at("local_position"));
        position.local_system_plane = scene_rotation(location.at("local_system_plane"));
        position.orbital_plane = scene_rotation(location.at("orbital_plane"));
        position.equatorial_plane = scene_rotation(location.at("equatorial_plane"));
        std::array<bool, std::size(scene_flags)> flags;
        std::array<double, std::size(scene_values)> values;
        for (size_t i = 0; i < flags.size(); ++i)
        {
            const auto& visibility = document.at("visibility");
            // Scenes saved before the disk toggle always displayed the dust.
            flags[i] = scene_flags[i].second == &show_debris_disks
                ? visibility.value(scene_flags[i].first, true)
                : visibility.at(scene_flags[i].first).get<bool>();
        }
        for (size_t i = 0; i < values.size(); ++i)
        {
            const auto& view = document.at("view");
            // Older scenes stored one combined brightness for stars and diffuse light.
            const char* key = scene_values[i].first;
            if (scene_values[i].second == &sky_brightness && !view.contains(key)) key = "brightness";
            values[i] = scene_number(view.at(key));
            if (scene_values[i].second == &sky_brightness && values[i] < 0)
                throw std::runtime_error("Negative sky brightness.");
        }
        if (document.at("view").at("zoom").get<double>() <= 0
            || document.at("view").at("gamma").get<double>() <= 0
            || std::abs(document.at("view").at("latitude").get<double>()) > half_pi)
            throw std::runtime_error("The scene camera is out of range.");

        const int observer = resolve_scene_reference(document.at("observer"));
        const int selection = resolve_scene_reference(document.at("selection"));
        const int tracking = resolve_scene_reference(document.at("tracking"));
        const int system = resolve_scene_reference(document.at("system_center"));
        if (observer < 0 && mode != vm_spaceship)
            throw std::runtime_error("This view mode requires an observer object.");
        if (mode == vm_system && system < 0) throw std::runtime_error("The scene is missing its system center.");

        if (observer >= 0) go_to_celestial_object(observer);
        else whereami = -1;
        selected = selection;
        trackidx = tracking;
        mycenobj = system >= 0 ? cels[system] : nullptr;
        velocity = center;
        spin = 0;
        dragging = dragged = false;
        view_mode = mode;
        vplane_mode = plane;
        viewer_dst = dst;
        viewer_locale = locale;
        cbolbls_selected_idx = label_mode;
        planets_lblcut = planet_limit;
        for (size_t i = 0; i < flags.size(); ++i) *scene_flags[i].second = flags[i];
        for (size_t i = 0; i < values.size(); ++i) *scene_values[i].second = values[i];
        const auto theme_index = std::find(themes.begin(), themes.end(), theme);
        if (theme_index != themes.end())
        {
            viewer_theme = theme;
            themes_selected_idx = theme_index - themes.begin();
            global_style.load(theme);
        }
        set_gamma(global_gamma);
        apply_default_style();
        here = position;
        save_viewer_latlon = false;
        JDnow = jd;
        simnow = seconds;
        redo_proper_motions = viewchanged = true;
        surface_phase_clock.fetch_add(1, std::memory_order_release);
        compute_object_draw_coordinates();
        return true;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}

namespace
{
    void load_astorb_worker(std::unordered_map<int, Planet*> by_number, std::unordered_map<std::string, Planet*> by_name)
    {
        std::string path = "catalogs" _FILESLASH "astorb" _FILESLASH "astorb.dat";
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

        if (!fp)
        {
            astorb_load_failed.store(true);
            astorb_loading.store(false);
            return;
        }

        fseek(fp, 0, SEEK_END);
        long long total_bytes = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (total_bytes <= 0)
        {
            total_bytes = 1;
        }

        std::vector<AstorbRow> temp_astorb;
        temp_astorb.reserve(1100000);

        char buffer[1024];
        char field[32];
        size_t count = 0;

        while (fgets(buffer, sizeof(buffer), fp))
        {
            if (astorb_cancel.load())
            {
                fclose(fp);
                astorb_loading.store(false);
                return;
            }

            AstorbRow row;
            row.cel = nullptr;

            //   8- 25  A18   ---     Name      Name or preliminary designation.
            CatalogReader::read_field_onebased(buffer, 8, 25, field);
            row.name = trim(field);

            //   1-  6  I6    ---     Planet    [1,]?+ Asteroid number (blank if unnumbered)
            CatalogReader::read_field_onebased(buffer, 1, 6, field);
            row.number = atoi(field);


            //  60- 64  F5.1  km      Diam      ? IRAS diameter (see E.F.Tedesco, pp.1151-1161; catalog <II/190>)
            CatalogReader::read_field_onebased(buffer, 60, 64, field);
            row.diam = atof(field);

            // 148-157  F10.6 deg     i         Inclination (3)
            CatalogReader::read_field_onebased(buffer, 148, 157, field);
            row.incl = atof(field);

            // 169-181  F13.8 AU      a         ? Semimajor axis (3)
            CatalogReader::read_field_onebased(buffer, 169, 181, field);
            row.sma = atof(field);

            if (row.number > 0)
            {
                auto it = by_number.find(row.number);
                if (it != by_number.end())
                {
                    row.cel = it->second;
                }
            }
            if (!row.cel && !row.name.empty())
            {
                auto it = by_name.find(row.name);
                if (it != by_name.end())
                {
                    row.cel = it->second;
                }
            }

            temp_astorb.push_back(std::move(row));
            count++;

            if ((count & 8191) == 0)
            {
                astorb_rows_loaded.store(count);
                long long pos = ftell(fp);
                float prog = (float)pos / (float)total_bytes;
                if (prog > 1.0f)
                {
                    prog = 1.0f;
                }
                astorb_load_progress.store(prog);
            }
        }

        fclose(fp);

        if (astorb_cancel.load())
        {
            astorb_loading.store(false);
            return;
        }

        astorb_rows_loaded.store(temp_astorb.size());
        astorb_load_progress.store(1.0f);
        astorb = std::move(temp_astorb);
        astorb_loaded.store(true);
        astorb_loading.store(false);
    }
}

void start_astorb_background_load()
{
    if (astorb_loaded.load() || astorb_loading.load())
    {
        return;
    }

    if (astorb_thread.joinable())
    {
        astorb_thread.join();
    }

    astorb_cancel.store(false);
    astorb_load_failed.store(false);
    astorb_load_progress.store(0.0f);
    astorb_rows_loaded.store(0);
    astorb_loading.store(true);

    std::unordered_map<int, Planet*> by_number;
    std::unordered_map<std::string, Planet*> by_name;
    for (int i = 0; cels[i]; ++i)
    {
        if (cels[i]->typeclass() == class_planet)
        {
            Planet* p = static_cast<Planet*>(cels[i]);
            if (p->asteroid_no > 0)
            {
                by_number[p->asteroid_no] = p;
            }
            if (p->name[0] != '\0')
            {
                by_name[p->name] = p;
            }
        }
    }

    astorb_thread = std::thread(load_astorb_worker, std::move(by_number), std::move(by_name));
}

void link_astorb_with_cels()
{
    if (!astorb_loaded.load() || astorb.empty())
    {
        return;
    }

    std::unordered_map<int, Planet*> by_number;
    std::unordered_map<std::string, Planet*> by_name;
    for (int i = 0; cels[i]; ++i)
    {
        if (cels[i]->typeclass() == class_planet)
        {
            Planet* p = static_cast<Planet*>(cels[i]);
            if (p->asteroid_no > 0)
            {
                by_number[p->asteroid_no] = p;
            }
            if (p->name[0] != '\0')
            {
                by_name[p->name] = p;
            }
        }
    }

    for (AstorbRow& row : astorb)
    {
        row.cel = nullptr;
        if (row.number > 0)
        {
            auto it = by_number.find(row.number);
            if (it != by_number.end())
            {
                row.cel = it->second;
                continue;
            }
        }
        if (!row.name.empty())
        {
            auto it = by_name.find(row.name);
            if (it != by_name.end())
            {
                row.cel = it->second;
            }
        }
    }
}
