#ifndef ALIENORUM_PERFORMANCE_OPTIONS_H
#define ALIENORUM_PERFORMANCE_OPTIONS_H

#include <array>

// Production switches; benchmark builds can compare each original path independently.
#ifndef PERF_P001
#define PERF_P001 1 // Look up active planets and moons in the frame's membership index.
#endif
#ifndef PERF_P002
#define PERF_P002 1 // Exclude inactive planets and moons from the frame's object candidates.
#endif
#ifndef PERF_P003
#define PERF_P003 1 // Clear projection and label state only for objects touched by the projection pass.
#endif
#ifndef PERF_P004
#define PERF_P004 1 // Update host statistics from dirty records instead of scanning every planet each frame.
#endif
#ifndef PERF_P005
#define PERF_P005 1 // Share projected object candidates for drawing and bright-source candidates for water glints.
#endif
#ifndef PERF_P006
#define PERF_P006 1 // Check only indexed objects with armed rise or set alerts.
#endif
#ifndef PERF_P007
#define PERF_P007 1 // Collect eclipse casters from active planets and moons and reuse their light-source ordering.
#endif
#ifndef PERF_P008
#define PERF_P008 0 // Cache celestial object classes in a contiguous array for frame passes.
#endif
#ifndef PERF_P012
#define PERF_P012 0 // Reuse the surface observer position and orientation when their inputs match.
#endif
#ifndef PERF_P013
#define PERF_P013 0 // Reuse the observer-relative vector computed during the object location update.
#endif
#ifndef PERF_P018
#define PERF_P018 0 // Record catalog lock acquisition counts and wait and hold times.
#endif
#ifndef PERF_P020
#define PERF_P020 1 // Reuse terrain mesh sampling patches, ring trigonometry, and certified water classifications.
#endif
#ifndef PERF_P021
#define PERF_P021 1 // Reuse noise sampling patches for the fallback skyline.
#endif
#ifndef PERF_P022
#define PERF_P022 1 // Cull terrain mesh sectors that are safely outside the camera view.
#endif
#ifndef PERF_P023
#define PERF_P023 1 // Retain terrain raster and projection buffers and reuse valid projection results.
#endif
#ifndef PERF_P024
#define PERF_P024 1 // Rasterize terrain triangles in tiles and skip tiles proven occluded by depth bounds.
#endif
#ifndef PERF_P025
#define PERF_P025 0 // Cache camera-independent terrain heights and retain horizon column buffers.
#endif
#ifndef PERF_P026
#define PERF_P026 0 // Simplify terrain mesh patches within a screen-space error bound and merge offscreen horizon strips.
#endif
#ifndef PERF_P028
#define PERF_P028 0 // Enable the prototype that keeps terrain noise results on the GPU without CPU readback.
#endif
#ifndef PERF_P029
#define PERF_P029 1 // Bound horizon ground painting by the base surface and terrain mesh coverage.
#endif
#ifndef PERF_P030
#define PERF_P030 0 // Share per-frame camera and surface projection calculations across horizon rendering passes.
#endif
#ifndef PERF_P031
#define PERF_P031 1 // Sample surface color, material, water, and vegetation together for scenery and waves.
#endif
#ifndef PERF_P036
#define PERF_P036 0 // Prefetch terrain height samples along the predicted walking path during idle time.
#endif
#ifndef SURFACE_PREFETCH_BUDGET_MS
#define SURFACE_PREFETCH_BUDGET_MS 0.25 // Maximum milliseconds of terrain prefetch work per idle slice.
#endif
#ifndef PERF_P037
#define PERF_P037 0 // Interpolate a local surface tile within error bounds where color and material are certified uniform.
#endif
#ifndef PERF_P039
#define PERF_P039 1 // Cull scenery chunks proven to lie behind the camera.
#endif
#ifndef PERF_P040
#define PERF_P040 1 // Compute observer-relative scenery coordinates on demand instead of projecting the whole patch.
#endif
#ifndef PERF_P041
#define PERF_P041 1 // Apply scenery range and apparent-size checks before computing bearings.
#endif
#ifndef PERF_P042
#define PERF_P042 0 // Draw plant crowns, trunks, and tiny plants in GPU-instanced batches.
#endif
#ifndef PERF_P043
#define PERF_P043 0 // Repair the previous frame's scenery depth order when changes are small.
#endif
#ifndef PERF_P049
#define PERF_P049 1 // Reuse projected, depth-sorted scenery when the view and terrain still match.
#endif
#ifndef PERF_P094
#define PERF_P094 1 // Queue saves to default.univ on a background writer.
#endif
#ifndef PERF_P090
#define PERF_P090 0 // Update GPU textures in place when their size and format match the existing allocation.
#endif
#ifndef PERF_P078
#define PERF_P078 0 // Warn once per body about a missing rotation period until a nonzero period is observed.
#endif
#ifndef PERF_P077
#define PERF_P077 0 // Reuse temporary frame buffers for galaxy, object, terrain, and scenery rendering.
#endif
#ifndef PERF_P073
#define PERF_P073 1 // Use the projected object list for picking when the view supports it.
#endif
#ifndef PERF_P068
#define PERF_P068 1 // Collect orbit-drawing candidates during the frame's object projection pass.
#endif
#ifndef PERF_P067
#define PERF_P067 1 // Clip galaxy images and the galaxy band where opaque ground hides them.
#endif
#ifndef PERF_P050
#define PERF_P050 1 // Cache eligible light-source colors and reuse the source buffer for water glints.
#endif
#ifndef PERF_P051
#define PERF_P051 1 // Reuse projected wave geometry while animation and lighting update each frame.
#endif
#ifndef PERF_P052
#define PERF_P052 1 // Skip hidden or dry wave spans and reuse certified uniform water samples.
#endif

namespace alienorum
{
    inline std::array<bool, 118> performance_reference = {};
    inline bool performance_enabled(unsigned int id)
    {
        bool compiled = true;
        switch (id)
        {
            case 1: compiled = PERF_P001; break;
            case 2: compiled = PERF_P002; break;
            case 3: compiled = PERF_P003; break;
            case 4: compiled = PERF_P004; break;
            case 5: compiled = PERF_P005; break;
            case 6: compiled = PERF_P006; break;
            case 7: compiled = PERF_P007; break;
            case 8: compiled = PERF_P008; break;
            case 12: compiled = PERF_P012; break;
            case 13: compiled = PERF_P013; break;
            case 18: compiled = PERF_P018; break;
            case 20: compiled = PERF_P020; break;
            case 21: compiled = PERF_P021; break;
            case 22: compiled = PERF_P022; break;
            case 23: compiled = PERF_P023; break;
            case 24: compiled = PERF_P024; break;
            case 25: compiled = PERF_P025; break;
            case 26: compiled = PERF_P026; break;
            case 28: compiled = PERF_P028; break;
            case 29: compiled = PERF_P029; break;
            case 30: compiled = PERF_P030; break;
            case 31: compiled = PERF_P031; break;
            case 36: compiled = PERF_P036; break;
            case 37: compiled = PERF_P037; break;
            case 39: compiled = PERF_P039; break;
            case 40: compiled = PERF_P040; break;
            case 41: compiled = PERF_P041; break;
            case 42: compiled = PERF_P042; break;
            case 43: compiled = PERF_P043; break;
            case 49: compiled = PERF_P049; break;
            case 50: compiled = PERF_P050; break;
            case 51: compiled = PERF_P051; break;
            case 52: compiled = PERF_P052; break;
            case 94: compiled = PERF_P094; break;
            case 90: compiled = PERF_P090; break;
            case 78: compiled = PERF_P078; break;
            case 77: compiled = PERF_P077; break;
            case 73: compiled = PERF_P073; break;
            case 68: compiled = PERF_P068; break;
            case 67: compiled = PERF_P067; break;
            default: break;
        }
#if defined(ALIENORUM_PERFORMANCE_BENCHMARK) && !defined(ALIENORUM_PERFORMANCE_FIXED)
        return compiled && id < performance_reference.size() && !performance_reference[id];
#else
        return compiled;
#endif
    }
}
#endif
