#pragma once

#include "star.h"

namespace alienorum
{
    inline bool is_catalog_sun(const Star& star)
    {
        return star.seqno == 0 && (std::string_view(star.name) == "Sun" || std::string_view(star.name) == "Sol");
    }
}
