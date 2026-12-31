#ifndef ALIENORUM_ALIENORUMID_H
#define ALIENORUM_ALIENORUMID_H

#include <string_view>
#include "star.h"

namespace alienorum
{
    inline std::string catalog_id_key(std::string_view id)
    {
        const auto separator = id.find(' ');
        if (separator == std::string_view::npos || separator < 2 || separator > 4 ||
            id.size() <= separator + 6 || id[separator + 4] != ' ' ||
            (id[separator + 5] != 'x' && id[separator + 5] != 'X') || id[separator + 6] != '0')
            return std::string(id);
        auto magnitude = id.substr(0, separator - 1);
        if (magnitude != "V" && magnitude != "v")
        {
            if (magnitude.front() == '-') magnitude.remove_prefix(1);
            if (magnitude.empty() || magnitude.find_first_not_of("0123456789") != std::string_view::npos)
                return std::string(id);
        }
        if (std::string_view("bcwyorpBCWYORP").find(id[separator - 1]) == std::string_view::npos ||
            id.substr(separator + 1, 3).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") !=
                std::string_view::npos)
            return std::string(id);
        const auto hash_start = separator + 6;
        const auto significant = id.find_first_not_of('0', hash_start);
        if (significant == std::string_view::npos ||
            std::string_view("123456789abcdefABCDEF").find(id[significant]) == std::string_view::npos)
            return std::string(id);
        const auto component = id.find(' ', significant);
        if (id.substr(significant, component - significant).find_first_not_of("0123456789abcdefABCDEF") !=
            std::string_view::npos || (component != std::string_view::npos &&
                (id.size() != component + 2 ||
                    std::string_view("BCDEFGHIJKLMNOPQRSTUVWXYZbcdefghijklmnopqrstuvwxyz").find(id.back()) ==
                        std::string_view::npos)))
            return std::string(id);
        std::string key(id.substr(0, hash_start));
        key += id.substr(significant);
        return key;
    }
}

#endif
