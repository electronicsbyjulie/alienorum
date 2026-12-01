#ifndef ALIENORUM_ALIENORUMID_H
#define ALIENORUM_ALIENORUMID_H

#include <string_view>
#include "star.h"

namespace alienorum
{
    inline bool has_catalog_hash(std::string_view id)
    {
        return id.find(" x") != std::string_view::npos;
    }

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

    inline bool is_catalog_sun(const Star& star)
    {
        return star.seqno == 0 && (std::string_view(star.name) == "Sun" || std::string_view(star.name) == "Sol");
    }

    inline bool valid_alienorum_id(std::string_view id)
    {
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        const auto first_space = id.find(' ');
        if (first_space == std::string_view::npos || first_space < 2) return false;
        const char color = id[first_space - 1];
        if (std::string_view("bcwyorp").find(color) == std::string_view::npos) return false;
        auto magnitude = id.substr(0, first_space - 1);
        const bool faint_primary = magnitude.size() == 2 && digit(magnitude.front());
        if (magnitude == "V")
        {
            if (color == 'p') return false;
        }
        else if (magnitude.front() == '-')
        {
            magnitude.remove_prefix(1);
            if (magnitude.empty() || magnitude.size() > 2 || magnitude.front() == '0' ||
                !digit(magnitude.front()) || !digit(magnitude.back())) return false;
        }
        else if (magnitude.size() > 2 || !digit(magnitude.front()) || !digit(magnitude.back()) ||
            (faint_primary && (magnitude.front() == '0' || color == 'p'))) return false;

        auto tail = id.substr(first_space + 1);
        if (tail.size() < 3) return false;
        constexpr std::string_view constellations =
            " And Ant Aps Aql Aqr Ara Ari Aur Boo CMa CMi CVn Cae Cam Cap Car Cas Cen Cep Cet Cha Cir Cnc Col Com CrA CrB Crt Cru Crv Cyg Del Dor Dra Equ Eri For Gem Gru Her Hor Hya Hyi Ind LMi Lac Leo Lep Lib Lup Lyn Lyr Men Mic Mon Mus Nor Oct Oph Ori Pav Peg Per Phe Pic PsA Psc Pup Pyx Ret Scl Sco Sct Ser Sex Sge Sgr Tau Tel TrA Tri Tuc UMa UMi Vel Vir Vol Vul ";
        const auto position = constellations.find(tail.substr(0, 3));
        if (position == std::string_view::npos || !position || position + 3 >= constellations.size() ||
            constellations[position - 1] != ' ' ||
            constellations[position + 3] != ' ') return false;
        tail.remove_prefix(3);
        if (tail.empty()) return true;
        if (tail.front() != ' ') return false;
        tail.remove_prefix(1);
        if (!tail.empty() && tail.front() == 'x')
        {
            tail.remove_prefix(1);
            const auto hex = [&](char c) { return digit(c) || (c >= 'a' && c <= 'f'); };
            bool nonzero = false;
            while (!tail.empty() && hex(tail.front()))
            {
                nonzero = nonzero || tail.front() != '0';
                tail.remove_prefix(1);
            }
            if (!nonzero) return false;
            if (tail.empty()) return true;
            if (tail.front() != ' ') return false;
            tail.remove_prefix(1);
        }
        else if (!tail.empty() && tail.front() >= '1' && tail.front() <= '9')
        {
            if (faint_primary) return false;
            do { tail.remove_prefix(1); } while (!tail.empty() && digit(tail.front()));
            if (tail.empty()) return true;
            if (tail.front() != ' ') return false;
            tail.remove_prefix(1);
        }
        return tail.size() == 1 && tail.front() >= 'B' && tail.front() <= 'Z';
    }

    inline std::string_view shown_alienorum_id(const CelestialObject& object)
    {
        if (object.typeclass() != class_star) return {};
        const auto& star = static_cast<const Star&>(object);
        return valid_alienorum_id(star.alienorumid) || (star.alienorumid == "-26" && is_catalog_sun(star))
            ? std::string_view(star.alienorumid) : std::string_view();
    }
}

#endif
