#pragma once
#include <array>
#include <utility>
#include <vector>

namespace alienorum
{
    class Star;
    struct DebrisBelt
    {
        unsigned hd;
        const char* id;
        double radiusAU, widthAU, aspect, inclination, positionAngle, solarLuminosity, dustFraction;
        bool widthLimit, aspectLimit;
        int inclinationLimit; // -1 upper, +1 lower, 0 unconstrained or measured
    };

    struct DebrisDraw
    {
        // Columns carry center and radial sigma, pole and vertical sigma,
        // display color and aspect correction, then projected bounds.
        std::array<float, 16> parameters;
        float zoom;
    };

    const DebrisBelt* debris_belt(Star& star);
    void queue_debris(const DebrisDraw& draw);
}

const std::vector<std::pair<int, const alienorum::DebrisBelt*>>& frame_debris_disks();
void draw_debris_disks();
