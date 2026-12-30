
#include <iostream>
#include "numeric.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cctype>
#include <set>
#include <memory>
#include <tuple>
#include <iomanip>
#include <locale>
#include <sstream>
#include <limits>
#include "cat.h"
#include "serial.h"
#include "alienorumid.h"
#include "../universe_load_progress.h"
#include "cons.h"
#include "wdcolor.h"
#include "savemodels.h"
#include "../background_file.h"
#include "../catalog_capture.h"

using namespace alienorum;


// Published inputs survive compact and readable saves. Recompute scenario outputs.
static void retain_published_inputs(json& record)
{
    const auto evidence = record.find("classification_evidence");
    if (evidence == record.end()) return;
    json retained = json::object();
    for (const char* key : {"published_observations", "bulk_composition", "atmosphere_observations"})
        if (evidence->contains(key)) retained[key] = (*evidence)[key];
    if (retained.empty()) record.erase(evidence);
    else *evidence = std::move(retained);
}

static bool is_alpha3(const char* s)
{
    return isalpha((unsigned char)s[0]) && isalpha((unsigned char)s[1]) && isalpha((unsigned char)s[2]);
}

static int skip_ws(const char* s, int i)
{
    while (isspace((unsigned char)s[i])) i++;
    return i;
}

// Bayer abbreviations include two-letter names and numbered forms such as Gam2Vel.
// Check the Greek prefix so ordinary object names still use the general name search.
static bool is_uppercase_short_greek(const char* s)
{
    return strlen(s) > 2 && isspace((unsigned char)s[2]) &&
        (!strncmp(s, "NU", 2) || !strncmp(s, "MU", 2) ||
         !strncmp(s, "PI", 2) || !strncmp(s, "XI", 2));
}

static bool looks_like_Bayer(const char* s)
{
    if (is_uppercase_short_greek(s)) return false;
    const int n = strlen(s);
    for (const auto &letter : Greek_letter)
    {
        const int prefix = std::min(3, (int)letter.size());
        if (n < prefix || strncasecmp(s, letter.c_str(), prefix))
        {
            continue;
        }
        int j = skip_ws(s, prefix);
        if (s[j] >= '1' && s[j] <= '9')
        {
            j++;
        }
        j = skip_ws(s, j);
        if (j + 3 <= n && is_alpha3(&s[j]) &&
            (j + 3 == n || isspace((unsigned char)s[j + 3])))
        {
            return true;
        }
    }
    return false;
}

// Equivalent to std::regex_search(s, R"([0-9]+\s*[A-Za-z]{3})"). [0-9]+ is greedy, but
// backtracking it can never help: any character exposed by giving back digits from a
// contiguous run is itself still a digit, which immediately fails the following
// (whitespace* then letter) check. So trying the maximal digit run at every digit
// position, with no backtracking, is exactly equivalent to the regex.
static bool looks_like_Flamsteed(const char* s)
{
    int n = strlen(s);
    for (int i=0; i<n; i++)
    {
        if (!isdigit((unsigned char)s[i])) continue;
        int j = i+1;
        while (j<n && isdigit((unsigned char)s[j])) j++;
        j = skip_ws(s, j);
        if (j+3<=n && is_alpha3(&s[j])) return true;
    }
    return false;
}

// Equivalent to std::regex_search(s, R"([0-9]+\s*G[.]?\s*[A-Za-z]{3})"), same reasoning
// as looks_like_Flamsteed for the digit run and whitespace runs; the optional '.' is a
// literal, so greedily consuming it when present (and not otherwise) is unambiguous.
static bool looks_like_Gould(const char* s)
{
    int n = strlen(s);
    for (int i=0; i<n; i++)
    {
        if (!isdigit((unsigned char)s[i])) continue;
        int j = i+1;
        while (j<n && isdigit((unsigned char)s[j])) j++;
        j = skip_ws(s, j);
        if (j>=n || s[j] != 'G') continue;
        j++;
        if (j<n && s[j] == '.') j++;
        j = skip_ws(s, j);
        if (j+3<=n && is_alpha3(&s[j])) return true;
    }
    return false;
}

static std::string search_key(const std::string &value)
{
    std::string key = value;
    for (char &c : key)
    {
        if (c >= 'A' && c <= 'Z') c += 0x20;
    }
    return key;
}

static std::string search_numbers(const std::string &value)
{
    std::string key;
    for (char c : value)
    {
        if (is_digit_or_dot(c)) key += c;
    }
    return key;
}

ExactStarSearchIndex::ExactStarSearchIndex(int first_star) : first_star(first_star), sky_end(first_star)
{
    for (int index = first_star; cels[index]; ++index)
    {
        if (cels[index]->typeclass() == class_star) add(index, *static_cast<Star*>(cels[index]));
    }
}

std::vector<int> ExactStarSearchIndex::sky_candidates(double declination, double radius)
{
    const auto band = [](double angle)
    {
        return static_cast<int>(std::clamp(90.0 + angle * fiftyseven, 0.0, 180.0));
    };
    if (declination_bands.empty() || sky_end > ncelobjs)
    {
        declination_bands.assign(181, {});
        sky_end = first_star;
    }
    for (; sky_end < ncelobjs; ++sky_end)
    {
        if (cels[sky_end]->deleted || cels[sky_end]->typeclass() != class_star) continue;
        const auto* star = static_cast<const Star*>(cels[sky_end]);
        if (std::isfinite(star->declination))
            declination_bands[band(star->declination)].push_back(sky_end);
    }
    std::vector<int> result;
    const int last = band(declination + radius);
    for (int bin = band(declination - radius); bin <= last; ++bin)
    {
        const auto& entries = declination_bands[bin];
        result.insert(result.end(), entries.begin(), entries.end());
    }
    return result;
}

void ExactStarSearchIndex::add(int index, const Star &star)
{
    const auto record = [index](auto &table, const auto &key)
    {
        auto &entries = table[key];
        if (std::find(entries.begin(), entries.end(), index) == entries.end()) entries.push_back(index);
    };
    record(names, search_key(star.name));
    for (const auto& alias : {star.local_name, std::string(star.Bayer), std::string(star.Flamsteed), star.alienorumid})
    {
        if (!alias.empty()) record(names, search_key(alias));
    }
    if (star.HD) record(aliases, stellar_alias_key("HD " + std::to_string(star.HD)));
    if (star.HIP) record(aliases, stellar_alias_key("HIP " + std::to_string(star.HIP)));
    for (const auto& number : star.supplemental_catalog_numbers()) record(aliases, stellar_alias_key(number));
    for (const auto &alias : star.catalog_aliases) record(aliases, stellar_alias_key(alias));
    for (const std::string &alias : {star.local_name, std::string(star.Bayer),
        std::string(star.Flamsteed), star.alienorumid})
    {
        if (!alias.empty()) record(aliases, search_key(alias));
    }
    const auto catalog_id = catalog_id_key(star.alienorumid);
    if (catalog_id != star.alienorumid) record(aliases, search_key(catalog_id));
    if (strlen(star.Gliese)) record(gliese, search_numbers(star.Gliese));
    if (star.BayerGrkno >= 0) record(greek, star.BayerGrkno);
    if (star.FlamsteedNo > 0) record(numbers, star.FlamsteedNo);
    if (star.GouldNo > 0) record(numbers, star.GouldNo);
    if (!star.gaia_wd_name.empty() || !star.WD.empty() || !wd_identifier_key(star.name).empty())
    {
        if (std::find(white_dwarfs.begin(), white_dwarfs.end(), index) == white_dwarfs.end()) white_dwarfs.push_back(index);
    }
}

std::vector<int> ExactStarSearchIndex::candidates(const char *term) const
{
    const std::string key = search_key(term);
    std::vector<int> result;
    const auto collect = [&result](const auto &table, const auto &value)
    {
        const auto found = table.find(value);
        if (found != table.end()) result.insert(result.end(), found->second.begin(), found->second.end());
    };
    // The reference search also accepts long display-name prefixes.
    for (auto entry = names.lower_bound(key); entry != names.end() && entry->first.compare(0, key.size(), key) == 0; ++entry)
    {
        result.insert(result.end(), entry->second.begin(), entry->second.end());
    }
    collect(aliases, key);
    const auto catalog_id = catalog_id_key(key);
    if (catalog_id != key) collect(aliases, catalog_id);
    collect(aliases, stellar_alias_key(term));
    collect(gliese, search_numbers(term));
    if (looks_like_Bayer(term)) collect(greek, grkno_from_abbrev(term));
    const int number = atoi(term);
    if (number) collect(numbers, number);
    if (key.compare(0, 2, "wd") == 0) result.insert(result.end(), white_dwarfs.begin(), white_dwarfs.end());
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

static int find_object_impl(const char* search_term, bool os, double ml, int levreq,
    const ExactStarSearchIndex *index, int *catalog_planet = nullptr)
{
    const bool indexed = index && os && levreq >= 0 && levreq <= 1;
    const std::vector<int> candidates = indexed ? index->candidates(search_term) : std::vector<int>();
    const auto object_at = [&](size_t position)
    {
        if (indexed) return position < candidates.size() ? candidates[position] : -1;
        return cels[position] ? static_cast<int>(position) : -1;
    };
    std::string gaia_term;
    if (strlen(search_term) >= 3 && !strncasecmp(search_term, "WD", 2))
    {
        for (const char *p = search_term; *p; p++)
        {
            if (*p > ' ')
            {
                gaia_term += (*p >= 'a' && *p <= 'z') ? *p - 'a' + 'A' : *p;
            }
        }
    }
    // A catalog's B1950 identifier outranks a published J2000 label with the same printed prefix.
    const std::string canonical_wd = gaia_term.compare(0, 3, "WDJ") == 0 ? "" : wd_identifier_key(gaia_term);
    if (!canonical_wd.empty())
    {
        int matched = -1;
        for (int cursor = 0, index; (index = object_at(cursor)) >= 0; ++cursor)
        {
            if (cels[index]->deleted || cels[index]->typeclass() != class_star) continue;
            if (wd_identifier_key(static_cast<Star*>(cels[index])->WD) != canonical_wd) continue;
            if (matched >= 0) return -1;
            matched = index;
        }
        if (matched >= 0) return matched;
    }
    const std::string requested_gaia = gaia_term.compare(0, 3, "WDJ") == 0 ? wd_identifier_key(gaia_term) : "";
    const std::string color_identity = wd_color_gaia_identifier(gaia_term);
    if (!color_identity.empty()) gaia_term = color_identity;
    if (gaia_term.compare(0, 3, "WDJ") == 0 &&
        gaia_term.find_first_not_of("0123456789+-.", 3) == std::string::npos)
    {
        for (int cursor = 0, index; (index = object_at(cursor)) >= 0; ++cursor)
        {
            if (cels[index]->deleted || cels[index]->typeclass() != class_star)
            {
                continue;
            }
            const std::string &name = static_cast<Star*>(cels[index])->gaia_wd_name;
            const size_t sign = name.find_first_of("+-");
            if (name == gaia_term || (sign != std::string::npos &&
                name.substr(0, 7) + name.substr(sign, 5) == gaia_term))
            {
                return index;
            }
        }
        // A TAP host can carry a WDJ designation as its name before Gaia metadata is available.
        if (!requested_gaia.empty())
        {
            int matched = -1;
            for (int cursor = 0, index; (index = object_at(cursor)) >= 0; ++cursor)
            {
                if (cels[index]->deleted || cels[index]->typeclass() != class_star) continue;
                const auto* star = static_cast<const Star*>(cels[index]);
                if (!star->gaia_wd_name.empty() || wd_identifier_key(star->name) != requested_gaia) continue;
                if (matched >= 0) return -1;
                matched = index;
            }
            if (matched >= 0) return matched;
        }
        // A host imported before the color-association pass may still have only its legacy identity.
        // Explicit Gaia records retain priority, and conflicting or ambiguous legacy records do not match.
        if (!color_identity.empty())
        {
            int matched = -1;
            for (int cursor = 0, index; (index = object_at(cursor)) >= 0; ++cursor)
            {
                if (cels[index]->deleted || cels[index]->typeclass() != class_star) continue;
                const Star* star = static_cast<Star*>(cels[index]);
                if (!star->gaia_wd_name.empty()) continue;
                if (wd_color_gaia_identifier(star->WD, true) != color_identity
                    && (!star->WD.empty() || wd_color_gaia_identifier(star->name) != color_identity)
                    && wd_color_gaia_identifier(star->Gliese, true) != color_identity) continue;
                if (matched >= 0) return -1;
                matched = index;
            }
            return matched;
        }
        return -1;
    }
    if (strlen(search_term) >= 3 && !strncasecmp(search_term, "WD", 2))
    {
        std::string id;
        for (const char *p = search_term + 2; *p; p++)
        {
            if (*p > ' ')
            {
                id += *p;
            }
        }
        if (!id.empty() && id.find_first_not_of("0123456789+-.") == std::string::npos)
        {
            const std::string search_key = wd_identifier_key("WD" + id);
            if (search_key.empty()) return -1;
            int matched = -1;
            for (int cursor = 0, index; (index = object_at(cursor)) >= 0; ++cursor)
            {
                if (cels[index]->typeclass() != class_star)
                {
                    continue;
                }
                std::string name;
                for (const char *p = cels[index]->name; *p; p++)
                {
                    if (*p > ' ')
                    {
                        name += *p;
                    }
                }
                if (wd_identifier_key(static_cast<Star*>(cels[index])->WD) == search_key ||
                    wd_identifier_key(name) == search_key)
                {
                    if (matched >= 0) return -1;
                    matched = index;
                }
            }
            return matched;
        }
    }
    int i, m, n, termi = atoi(search_term);
    Star *s;

    // if (!strcmp(search_term, cels[0]->name)) return 0;

    uint32_t is_hd  = ((search_term[0]&0x5f) == 'H' && (search_term[1]&0x5f) == 'D') ? atoi(&search_term[2]) : 0,
        is_hip = ((search_term[0]&0x5f) == 'H' && (search_term[1]&0x5f) == 'I' && (search_term[2]&0x5f) == 'P') ? atoi(&search_term[3]) : 0;
    int result = -1;
    const char *match_cons = nullptr;
    char match_comp = 0;
    n = strlen(search_term);
    if (n > 2 && search_term[n-2] == ' '
        && ((search_term[n-1] >= 'A' && search_term[n-1] <= 'Z') || (search_term[n-1] >= 'a' && search_term[n-1] <= 'z')))
        match_comp = search_term[n-1];
    else if ((is_hd || is_hip) && n > 2 && search_term[n - 1] >= 'A' && search_term[n - 1] <= 'Z')
    {
        const char* number = search_term + skip_ws(search_term, is_hd ? 2 : 3);
        if (std::all_of(number, search_term + n - 1, [](unsigned char c) { return std::isdigit(c); }))
            match_comp = search_term[n - 1];
    }

    if (is_hd && is_hd <= MAX_HD && hdcache && hdcache[is_hd] && (os || (match_comp < 'a')))   // if comp is lower case and a star is not required, we might be looking for a planet.
    {
        s = hdcache[is_hd];
        if (match_comp)
        {
            // A component letter was explicitly asked for. Only ever return it if it actually
            // exists as its own registered member.
            Star *b = s->multisys ? s->multisys->get_member(match_comp) : nullptr;
            if (b) return b->seqno;
        }
        else return s->seqno;
    }
    if (is_hip && hipcache && is_hip <= MAX_HIP && hipcache[is_hip] && (os || (match_comp < 'a')))
    {
        s = hipcache[is_hip];
        if (match_comp)
        {
            Star *b = s->multisys ? s->multisys->get_member(match_comp) : nullptr;
            if (b) return b->seqno;
        }
        else return s->seqno;
    }
    if ((is_hd || is_hip) && (os || !match_comp))
    {
        // Cached companions can exist before their system membership is rebuilt.
        // Reuse an exact component name instead of constructing a second copy.
        if (match_comp)
        {
            for (int cursor = 0, index; (index = object_at(cursor)) >= 0; ++cursor)
            {
                if (!cels[index]->deleted && cels[index]->typeclass() == class_star &&
                    !strcmp(cels[index]->name, search_term)) return index;
            }
        }
        for (int cursor = 0, object; (object = object_at(cursor)) >= 0; ++cursor)
        {
            if (cels[object]->deleted || cels[object]->typeclass() != class_star) continue;
            const Star* star = static_cast<Star*>(cels[object]);
            if (!match_comp && ((is_hd && star->HD == is_hd) || (is_hip && star->HIP == is_hip))) return object;
        }
        return -1;
    }

    bool is_gliese = (((search_term[0]&0x5f) == 'G' && (search_term[1]&0x5f) == 'L' && (search_term[2] <= '9'))
        || ((search_term[0]&0x5f) == 'G' && (search_term[1]&0x5f) == 'L' && (search_term[2]&0x5f) == 'I' && (search_term[3]&0x5f) == 'E' && (search_term[4]&0x5f) == 'S' && (search_term[5]&0x5f) == 'E')
        || ((search_term[0]&0x5f) == 'G' && (search_term[1]&0x5f) == 'J' && (search_term[2] <= '9'))
        || ((search_term[0]&0x5f) == 'W' && (search_term[1]&0x5f) == 'O' && (search_term[2] <= '9'))
        || ((search_term[0]&0x5f) == 'W' && (search_term[1]&0x5f) == 'O' && (search_term[2]&0x5f) == 'O' && (search_term[3]&0x5f) == 'L' && (search_term[4]&0x5f) == 'L' && (search_term[5]&0x5f) == 'E')
        || ((search_term[0]&0x5f) == 'N' && (search_term[1]&0x5f) == 'N' && (search_term[2] <= '9') && (search_term[3] <= '9'))
        ) && contains_digits_or_dots(search_term);

    if ((search_term[0]&0x5f) == 'W' && (search_term[1]&0x5f) == 'O' && (search_term[2]&0x5f) == 'L' && (search_term[3]&0x5f) == 'F')
        is_gliese = false;                      // AND IT COULDN'T BE MORE FALSE. WOLF != WOLLEY, GOT IT DISMAL COMPUTER?

    int co = n-3;
    if (match_comp) co -= 2;
    if (co>1 && search_term[co-1] <= '9' && ((search_term[co] >= 'A' && search_term[co] <= 'Z') || (search_term[co] >= 'a' && search_term[co] <= 'z'))
        && ((search_term[co+1] >= 'A' && search_term[co+1] <= 'Z') || (search_term[co+1] >= 'a' && search_term[co+1] <= 'z'))
        && ((search_term[co+2] >= 'A' && search_term[co+2] <= 'Z') || (search_term[co+2] >= 'a' && search_term[co+2] <= 'z'))
        )
        match_cons = &search_term[co];

    Constellation *cons2match = nullptr;
    n = constellations.size();
    if (match_cons)
    {
        for (i=0; !cons2match && i<n; i++)
        {
            if (!strcasecmp(match_cons, constellations[i].abbrev.c_str())
                || !strncasecmp(match_cons, constellations[i].name.c_str(), 3))
            {
                cons2match = &constellations[i];
            }
        }
    }

    bool is_Bayer = ((search_term[0] >= 'A' && search_term[0] <= 'Z') || (search_term[0] >= 'a' && search_term[0] <= 'z'))
        ? looks_like_Bayer(search_term) : false;
    bool is_Flamsteed = (search_term[0] >= '0' && search_term[0] <= '9')
        ? looks_like_Flamsteed(search_term) : false;
    bool is_Gould = (search_term[0] >= '0' && search_term[0] <= '9')
        ? looks_like_Gould(search_term) : false;
    const int bayer_index = is_Bayer ? grkno_from_abbrev(search_term) : -1;
    std::string supplemental_catalog_number;
    if (os)
    {
        const auto key = stellar_alias_key(search_term);
        for (const std::string_view prefix : {"HR", "SAO", "SB9", "CCDM", "BD+", "BD-", "CD+", "CD-", "CP+", "CP-"})
        {
            if (key.compare(0, prefix.size(), prefix) == 0 && key.size() > prefix.size() &&
                std::isdigit(static_cast<unsigned char>(key[prefix.size()])))
            {
                supplemental_catalog_number = key;
                break;
            }
        }
    }

    // These constellation-scoped maps are O(log n) lookups, so try them before paying
    // for the full linear scan below.
    if (cons2match && is_Bayer)
    {
        const auto entry = cons2match->Bayer_stars.find(bayer_index);
        if (entry != cons2match->Bayer_stars.end())
        {
            Star *match = entry->second;
            if (match_comp && match_comp != 'A')
            {
                match = match->multisys ? match->multisys->get_member(match_comp) : nullptr;
            }
            if (match && !match->deleted)
            {
                return match->seqno;
            }
        }
    }

    if (cons2match && is_Flamsteed)
    {
        i = atoi(search_term);
        if (cons2match->Flamsteed_stars.find(i) != cons2match->Flamsteed_stars.end())
            return cons2match->Flamsteed_stars[i]->seqno;
    }

    if (cons2match && is_Gould)
    {
        i = atoi(search_term);
        if (cons2match->Gould_stars.find(i) != cons2match->Gould_stars.end())
            return cons2match->Gould_stars[i]->seqno;
    }

    const std::string catalog_id = catalog_id_key(search_term);
    const bool hash_query = catalog_id.find(" x") != std::string::npos || catalog_id.find(" X") != std::string::npos;
    for (int cursor = 0; (i = object_at(cursor)) >= 0; ++cursor)
    {
        if (cels[i]->deleted) continue;
        if (os && (cels[i]->typeclass() != class_star)) continue;
        Star* s = (Star*)cels[i];
        if (!strcmp(cels[i]->name, search_term)
            || (cels[i]->typeclass() == class_star && !s->alienorumid.empty()
                && (!strcasecmp(s->alienorumid.c_str(), search_term) || (hash_query &&
                    !strcasecmp(catalog_id_key(s->alienorumid).c_str(), catalog_id.c_str())))))
        {
            result = i;
            break;
        }
        if (catalog_planet && *catalog_planet < 0 && cels[i]->typeclass() == class_planet)
        {
            const auto* planet = static_cast<const Planet*>(cels[i]);
            if (!planet->catalog_designation.empty() && !strcasecmp(planet->catalog_designation.c_str(), search_term))
                *catalog_planet = i;
        }
        if (cels[i]->typeclass() == class_star)
        {
            if (!supplemental_catalog_number.empty())
            {
                for (const auto& number : s->supplemental_catalog_numbers())
                    if (stellar_alias_key(number) == supplemental_catalog_number) return i;
            }
            for (const std::string& alias : {s->local_name, std::string(s->Bayer), std::string(s->Flamsteed)})
            {
                if (!alias.empty() && !strcasecmp(alias.c_str(), search_term)) return i;
            }
        }
        if (match_cons && cels[i]->typeclass() == class_star
            && (    (s->constellation[0] & 0x5f) != (match_cons[0] & 0x5f)
                ||  (s->constellation[1] & 0x5f) != (match_cons[1] & 0x5f)
                ||  (s->constellation[2] & 0x5f) != (match_cons[2] & 0x5f)
                )) continue;
        if (match_comp && is_gliese && cels[i]->typeclass() == class_star
            && has_same_numbers(s->Gliese, search_term))
        {
            // Published component letters belong to the identifier, even when
            // the star has a proper display name with no trailing letter.
            const std::string identifier = trim(s->Gliese);
            if (!identifier.empty() && identifier.back() == match_comp) return i;
        }
        if (match_comp)
        {
            m = strlen(cels[i]->name);
            if (cels[i]->name[m-2] == ' ' && cels[i]->name[m-1] != match_comp) continue;
            if (match_comp != 'A' && cels[i]->name[m-2] != ' ') continue;
        }
        if (cels[i]->typeclass() == class_star)
        {
            if (s->apparent_magnitude > ml) continue;
            if (is_Bayer && match_cons && s->BayerGrkno == bayer_index)
            {
                return i;
            }
            if (is_gliese && has_same_numbers(s->Gliese, search_term))
            {
                result = i;
                break;
            }
        }
    }
    if (is_gliese)
    {
        return result;
    }
    // Uppercase variable designations must not fall back to a Greek name differing in case.
    if (is_uppercase_short_greek(search_term)) return result;
    if (is_Bayer && match_cons)
    {
        // A catalog identifier must not turn into a different Greek letter through fuzzy matching.
        return result;
    }

    if (match_cons && termi)
    {
        // TODO: put Bayer search in here too.
        if (result < 0 && !is_Gould) for (int cursor = 0; (i = object_at(cursor)) >= 0; ++cursor)
        {
            if (cels[i]->deleted) continue;
            s = (cels[i]->typeclass() == class_star) ? ((Star*)cels[i]) : nullptr;
            if (!s) continue;
            if (!s->matches_constellation(match_cons)) continue;
            if (termi == s->FlamsteedNo)
            {
                if (match_comp)
                {
                    m = strlen(cels[i]->name);
                    if (cels[i]->name[m-2] == ' ' && cels[i]->name[m-1] != match_comp) continue;
                    if (match_comp != 'A' && cels[i]->name[m-2] != ' ') continue;
                }
                result = i;
            }
        }
        if (result < 0) for (int cursor = 0; (i = object_at(cursor)) >= 0; ++cursor)
        {
            if (cels[i]->deleted) continue;
            s = (cels[i]->typeclass() == class_star) ? ((Star*)cels[i]) : nullptr;
            if (!s) continue;
            if (!s->matches_constellation(match_cons)) continue;
            if (termi == s->GouldNo)
            {
                if (match_comp)
                {
                    m = strlen(cels[i]->name);
                    if (cels[i]->name[m-2] == ' ' && cels[i]->name[m-1] != match_comp) continue;
                    if (match_comp != 'A' && cels[i]->name[m-2] != ' ') continue;
                }
                result = i;
            }
        }

        if (os) return result;
    }

    // Catalog callers pass zero to disable fuzzy matching. In particular, the
    // first solar-system pass encounters moon centers not yet in the catalog.
    // No edit distance can pass that limit, so skip the full alias scan.
    if (levreq <= 0) return result;

    // With an exclusive limit of one, only zero distance can match. Avoid
    // allocating an edit-distance matrix for every alias in the catalog.
    const auto search_distance = [&levreq](const std::string &a, const std::string &b)
    {
        if (levreq != 1) return Damerau_Levenshtein(a, b);
        if (a.size() != b.size()) return 1;
        for (size_t index = 0; index < a.size(); ++index)
        {
            const char x = a[index] >= 'A' && a[index] <= 'Z' ? a[index] + 0x20 : a[index];
            const char y = b[index] >= 'A' && b[index] <= 'Z' ? b[index] + 0x20 : b[index];
            if (x != y) return 1;
        }
        return 0;
    };
    char buffer[256];
    if (result < 0)
    {
        std::string lookstr = search_term;
        int looklen = strlen(search_term);
        for (int cursor = 0; (i = object_at(cursor)) >= 0; ++cursor)
        {
            if (cels[i]->deleted) continue;
            s = (cels[i]->typeclass() == class_star) ? ((Star*)cels[i]) : nullptr;
            if (os && !s) continue;
            if (match_comp)
            {
                m = strlen(cels[i]->name);
                if (cels[i]->name[m-2] == ' ' && cels[i]->name[m-1] != match_comp) continue;
                if (match_comp != 'A' && cels[i]->name[m-2] != ' ') continue;
            }
            if (match_cons && s
                && (    (s->constellation[0] & 0x5f) != (match_cons[0] & 0x5f)
                    ||  (s->constellation[1] & 0x5f) != (match_cons[1] & 0x5f)
                    ||  (s->constellation[2] & 0x5f) != (match_cons[2] & 0x5f)
                )) continue;

            if (s && strlen(s->Gliese)                    // HOW MANY TIMES DO I HAVE TO BEAT THIS INTO YOU, COMPUTER.
                && (lookstr[0]&0x5f) == 'W' && (lookstr[1]&0x5f) == 'O' && (lookstr[2]&0x5f) == 'L' && (lookstr[3]&0x5f) == 'F'
                && has_same_numbers(s->Gliese, lookstr.c_str()))
                continue;

            if (!cels[i]->namelen) cels[i]->namelen = strlen(cels[i]->name);
            memcpy(buffer, cels[i]->name, cels[i]->namelen);
            buffer[cels[i]->namelen] = 0;
            if (levreq > 1 && looklen > 0.666 * cels[i]->namelen)
            {
                buffer[looklen] = 0;
            }

            int lev = (!s || has_same_numbers(cels[i]->name, lookstr.c_str())) 
                    ? search_distance(buffer, lookstr)
                    : 1e9;

            if (s)
            {
                int lev1;
                if (s->local_name.size())
                {
                    lev1 = search_distance(s->local_name, lookstr);
                    if (lev1 < lev) lev = lev1;
                }
                
                for (const auto& alias : s->catalog_aliases)
                {
                    if (!has_same_numbers(alias.c_str(), lookstr.c_str())) continue;
                    lev1 = search_distance(alias, lookstr);
                    if (lev1 < lev) lev = lev1;
                }

                // Bayer check
                lev1 = has_same_numbers(s->Bayer, lookstr.c_str()) 
                    ? search_distance(s->Bayer, lookstr)
                    : 1e9;
                if (lev1 < lev) lev = lev1;
                
                // Flamsteed check
                lev1 = has_same_numbers(s->Flamsteed, lookstr.c_str()) 
                    ? search_distance(s->Flamsteed, lookstr)
                    : 1e9;
                if (lev1 < lev) lev = lev1;
            }

            if (lev < levreq)
            {
                levreq = lev;
                result = i;
                if (!lev) break;
            }
        }
    }

    #if 0
    if (result >= 0)
        std::cout << search_term << " = " << cels[result]->name << " with lev " << levreq << std::endl << std::flush;
    else
        std::cout << "This steaming pile of a search function has dismally failed yet again to identify " <<
            search_term << " with a Damerau-Levenshtein requirement of " << levreq << "." << std::endl << std::flush;
    #endif

    return result;
}

int find_object(const char *term, bool stars, double limit, int distance, const ExactStarSearchIndex *index)
{
    const auto aliases = stellar_alias_matches(term);
    // The exoplanet catalogs spell Alpha as Alf. Match the catalog's Bayer keys.
    std::string bayer_term;
    if (aliases.empty() && !strncasecmp(term, "alf", 3) && (std::isspace(static_cast<unsigned char>(term[3]))
        || std::isdigit(static_cast<unsigned char>(term[3]))))
    {
        bayer_term = std::string("Alp") + (term + 3);
        if (looks_like_Bayer(bayer_term.c_str())) term = bayer_term.c_str();
    }
    // Published system letters are not internal companion slots.
    if (aliases.size() == 1 && aliases.front()->stellar_system.is_object())
    {
        Star* match = aliases.front();
        const int object = match->seqno;
        if (object >= 0 && object < ncelobjs && cels[object] == match && !match->deleted) return object;
    }
    // Resolve exact identities before considering any approximate display-name match.
    int catalog_planet = -1;
    const int exact = find_object_impl(term, stars, limit, distance > 0 ? 1 : 0,
        index, stars ? nullptr : &catalog_planet);
    if (exact >= 0) return exact;
    if (!stars)
    {
        const std::string query = trim(term);
        if (query.size() > 2 && query[query.size() - 2] == ' ' && query.back() >= 'b' && query.back() <= 'z')
        {
            const std::string host_name = query.substr(0, query.size() - 2);
            const int host = find_object(host_name.c_str(), true, limit, 1, index);
            if (host >= 0)
            {
                int planet = -1;
                for (int object = 0; cels[object]; ++object)
                {
                    if (cels[object]->deleted || cels[object]->typeclass() != class_planet) continue;
                    const Planet* candidate = static_cast<Planet*>(cels[object]);
                    if (!candidate->orbit || candidate->orbit->center != cels[host]) continue;
                    const std::string designation = !candidate->display_designation.empty() ? candidate->display_designation
                        : (candidate->origname.empty() ? candidate->name : candidate->origname);
                    if (designation.size() < 2 || designation.back() != query.back()) continue;
                    if (planet >= 0) return -1;
                    planet = object;
                }
                if (planet < 0 && catalog_planet >= 0 && cels[catalog_planet]->orbit
                    && cels[catalog_planet]->orbit->center == cels[host] &&
                    static_cast<const Planet*>(cels[catalog_planet])->display_designation.empty()) return catalog_planet;
                // A known host with no such planet must not match another system.
                return planet;
            }
        }
    }
    if (catalog_planet >= 0) return catalog_planet;
    if (aliases.empty()) return distance <= 1 ? exact : find_object_impl(term, stars, limit, distance, index);
    const std::string wd_key = wd_identifier_key(term);
    if (!wd_key.empty())
    {
        // A rejected canonical WD designation remains rejected even when a
        // source lists that designation as an alias of one candidate.
        for (int object = 0; cels[object]; ++object)
        {
            if (cels[object]->deleted || cels[object]->typeclass() != class_star) continue;
            const Star *match = static_cast<Star*>(cels[object]);
            if (wd_identifier_key(match->WD) == wd_key || wd_identifier_key(match->name) == wd_key) return -1;
        }
    }
    int result = -1;
    for (Star *match : aliases)
    {
        const int object = match->seqno;
        if (object < 0 || object >= ncelobjs || cels[object] != match || match->deleted) continue;
        if (result >= 0 && result != object) return -1;
        result = object;
    }
    return result;
}

static std::string serialized_object_key(CelestialObject* cel)
{
    std::string key = cel->name;
    CelestialObject *cursor = cel;
    int depth = 0;
    while (cursor->orbit && cursor->orbit->center && depth++ < 100)
    {
        cursor = cursor->orbit->center;
        key = std::string(cursor->name) + std::string(".") + key;
    }
    return key;
}

namespace
{
    using SaveNames = std::vector<std::pair<std::string, std::string>>;
    json readable_aliases(json value, bool expand)
    {
        static const SaveNames names =
        {
            {"absolute_magnitude", "absmagn"}, {"apparent_magnitude", "appmagn"},
            {"apparent_magnitude_estimated", "appmagn_est"}, {"distance", "dist"},
            {"distance_known", "dist_knwn"}, {"declination", "decl"}, {"right_ascension", "RA"},
            {"proper_motion_RA", "pmRA"}, {"proper_motion_decl", "pmdec"}, {"radial_velocity", "radvel"},
            {"space_velocity", "space_vel"},
            {"parallax", "plx"}, {"epoch", "epch"}, {"equinox", "eqnx"},
            {"temperature", "temp"}, {"typeclass", "cls"}, {"type", "typ"},
            {"spectral_type", "sptyp"}, {"location", "loc"}, {"orbit", "orb"},
            {"system_center", "sys_cen"}, {"galactic_center", "gal_cen"},
            {"local_position", "loc_pos"}, {"local_system_plane", "loc_sys_pln"},
            {"orbital_plane", "orb_pln"}, {"equatorial_plane", "eq_pln"},
            {"center_name", "cen_name"}, {"semimajor_axis", "semimaj_axis"},
            {"period", "per"}, {"eccentricity", "ecc"}, {"inclination", "incl"},
            {"ascending_node", "asc_node"}, {"arg_periapsis", "arg_peri"},
            {"mean_anomaly", "mean_anom"}, {"heliocentric_inclination", "heliocen_incl"},
            {"heliocentric_node", "heliocen_node"}, {"sidereal_rotational_period", "sider_rot_per"},
            {"volumetric_mean_radius", "vol_mean_rad"}, {"obliquity", "oblq"},
            {"oblateness", "oblt"}, {"precession", "prec"}, {"lon_J2000_offset", "lon_J2000_offst"},
            {"orbit_center_codes", "orb_cen_cds"}, {"map_inverted", "map_inv"},
            {"fictitious_map_height", "fic_map_ht"}, {"stellar_metallicity", "stmet"},
            {"stellar_rotation", "strot"}, {"stellar_system", "stsys"},
            {"estimated", "est"}, {"inclination_supplied", "incl_suppl"}, {"node_supplied", "node_suppl"},
            {"stellar_abundances", "st_abund"}, {"system", "sys"},
            {"atmosphere", "atmos"}, {"composition", "gases"}, {"surface_pressure", "surf_pressure"},
            {"mass_evidence", "mass_evid"}, {"radius_evidence", "rad_evid"},
            {"catalog_designation", "cat_desig"}, {"display_designation", "disp_desig"},
            {"wd_temperature_source", "wd_temp_src"}, {"wd_color_source", "wd_color_src"},
            {"wd_color_revision", "wd_color_rev"}, {"error_upper_dex", "err_up_dex"},
            {"error_lower_dex", "err_lo_dex"},
            {"source", "src"}, {"constellation", "cons"}, {"is_orbit_multiple", "is_orb_mult"},
            {"has_planets", "has_plnts"}, {"has_hz_planets", "has_hz_plnts"},
            {"lock_equatorial_plane", "lock_eq_pln"}, {"lock_system_plane", "lock_sys_pln"},
            {"plant_trunk_height", "plant_trunk_ht"}, {"plant_crown_oblateness", "plant_crown_oblt"},
            {"a", "angle"}, {"v", "axis"}
        };
        static const std::map<std::string, std::string> forward(names.begin(), names.end());
        static const auto reverse = []()
        {
            std::map<std::string, std::string> result;
            for (const auto& pair : names) result.emplace(pair.second, pair.first);
            return result;
        }();
        if (value.is_array())
        {
            for (auto& item : value) item = readable_aliases(std::move(item), expand);
            return value;
        }
        if (!value.is_object()) return value;
        const auto& aliases = expand ? reverse : forward;
        json result = json::object();
        for (auto& item : value.items())
        {
            std::string key = item.key();
            const bool literal = expand && !key.empty() && key.front() == '~';
            const auto alias = aliases.find(key);
            if (literal) key.erase(0, 1);
            else if (alias != aliases.end()) key = alias->second;
            else if (!expand && ((!key.empty() && key.front() == '~') || reverse.count(key))) key = "~" + key;
            result[key] = readable_aliases(std::move(item.value()), expand);
        }
        return result;
    }

    const SaveNames& save_names()
    {
        static const SaveNames names =
        {
            {"!name", "n"}, {"!origname", "on"}, {"!origcenname", "oc"},
            {"typeclass", "c"}, {"type", "t"}, {"location", "l"}, {"orbit", "o"},
            {"mass", "m"}, {"volumetric_mean_radius", "r"}, {"temperature", "T"}, {"temperature_supplied", "Ts"},
            {"absolute_magnitude", "M"}, {"apparent_magnitude", "V"},
            {"BV_color", "bv"}, {"is_bv_observed", "bvo"}, {"UB_color", "ub"}, {"RI_color", "ri"}, {"VR_color", "vr"},
            {"right_ascension", "ra"}, {"declination", "de"}, {"distance", "d"},
            {"distance_known", "dk"}, {"epoch", "e"}, {"user_added", "ua"},
            {"sidereal_rotational_period", "rot"}, {"obliquity", "ob"}, {"equinox", "eq"},
            {"lock_system_plane", "ls"}, {"lock_equatorial_plane", "le"},
            {"rnd_seed", "rs"}, {"transparent_clouds", "tc"}, {"albedo", "ab"},
            {"atmosphere", "at"}, {"surface_pressure", "p"}, {"composition", "cp"},
            {"pressure_supplied", "ps"}, {"static_clouds", "sc"}, {"has_water", "w"},
            {"value_dex", "val"}, {"ratio", "rt"}, {"source", "src"},
            {"error_upper_dex", "eu"}, {"error_lower_dex", "el"},
            {"stellar_metallicity", "z"}, {"fictional_origin", "f"}, {"stellar_system", "sy"},
            {"galactic_center", "gc"}, {"system_center", "s"}, {"local_position", "p3"},
            {"local_system_plane", "sp"}, {"orbital_plane", "op"}, {"equatorial_plane", "ep"},
            {"center_name", "cn"}, {"semimajor_axis", "sma"}, {"period", "P"},
            {"eccentricity", "ec"}, {"inclination", "i"}, {"ascending_node", "an"},
            {"arg_periapsis", "ap"}, {"mean_anomaly", "ma"},
            {"heliocentric_inclination", "hi"}, {"heliocentric_node", "hn"},
            {"mass_evidence", "me"}, {"radius_evidence", "re"},
            {"catalog_designation", "cd"}, {"display_designation", "dd"},
            {"batch", "b"}, {"component", "co"}, {"system_index", "si"},
            {"minimum_spacing_ly", "ms"}, {"age_gyr", "age"}, {"disk_position_ly", "dp"},
            {"designation", "dn"}, {"proper_name", "pn"}, {"anchor", "ac"},
            {"motion", "mv"}, {"epoch_position_m", "p0"}, {"velocity_m_s", "vel"}
        };
        return names;
    }

    bool save_point_key(const std::string& key)
    {
        static const std::set<std::string> keys = {"galactic_center", "system_center", "local_position", "v",
            "center_ly", "disk_position_ly", "epoch_position_m", "velocity_m_s", "origin_mly", "east", "height_axis", "south"};
        return keys.count(key);
    }

    json save_aliases(json value, bool expand)
    {
        if (value.is_array())
        {
            for (auto& item : value) item = save_aliases(std::move(item), expand);
            return value;
        }
        if (!value.is_object()) return value;
        static const std::map<std::string, std::string> forward(save_names().begin(), save_names().end());
        static const auto reverse = []()
        {
            std::map<std::string, std::string> result;
            for (const auto& pair : save_names()) result.emplace(pair.second, pair.first);
            return result;
        }();
        const auto& names = expand ? reverse : forward;
        json result = json::object();
        for (auto item = value.begin(); item != value.end(); ++item)
        {
            std::string key = item.key();
            const auto found = names.find(key);
            const bool literal = expand && !key.empty() && key[0] == '~';
            if (literal) key.erase(0, 1);
            else if (found != names.end()) key = found->second;
            else if (!expand && ((!key.empty() && key[0] == '~') || reverse.count(key))) key = "~" + key;
            if (!expand && save_point_key(item.key()) && item.value().is_array()) key = "~" + item.key();
            const std::string& physical_key = expand ? key : item.key();
            if (!expand && save_point_key(physical_key) && item.value().is_object()
                && item.value().size() == 3 && item.value().contains("x") && item.value().contains("y") && item.value().contains("z"))
                result[key] = {item.value()["x"], item.value()["y"], item.value()["z"]};
            else if (expand && !literal && save_point_key(physical_key) && item.value().is_array() && item.value().size() == 3)
                result[key] = {{"x", item.value()[0]}, {"y", item.value()[1]}, {"z", item.value()[2]}};
            else result[key] = save_aliases(std::move(item.value()), expand);
        }
        return result;
    }

    void save_prune(json& value, const json& defaults)
    {
        if (!value.is_object() || !defaults.is_object()) return;
        for (auto item = value.begin(); item != value.end();)
        {
            auto match = defaults.find(item.key());
            if (match == defaults.end()) { ++item; continue; }
            if (item.value().is_object() && match->is_object() && !save_point_key(item.key()))
            {
                save_prune(item.value(), *match);
                if (item.value().empty()) { item = value.erase(item); continue; }
            }
            else if (item.value() == *match) { item = value.erase(item); continue; }
            ++item;
        }
    }

    void save_merge(json& value, const json& defaults)
    {
        for (auto item = defaults.begin(); item != defaults.end(); ++item)
        {
            if (!value.contains(item.key())) value[item.key()] = item.value();
            else if (value[item.key()].is_object() && item.value().is_object())
                save_merge(value[item.key()], item.value());
        }
    }

    json save_defaults(int object_class)
    {
        thread_local std::map<int, json> defaults;
        auto found = defaults.find(object_class);
        if (found != defaults.end()) return found->second;
        json value;
        capture_access([&]()
        {
            switch (object_class)
            {
                case class_star: { Star object; value = object.to_json(); break; }
                case class_planet: { Planet object; value = object.to_json(); break; }
                case class_moon: { Moon object; value = object.to_json(); break; }
                case class_galaxy: { Galaxy object; value = object.to_json(); break; }
                case class_comet: { Comet object; value = object.to_json(); break; }
                case class_satellite: { Satellite object; value = object.to_json(); break; }
                default: throw std::runtime_error("Unknown save class");
            }
        });
        defaults.emplace(object_class, value);
        return value;
    }

    bool same_saved_plane(const json& left, const json& right)
    {
        if (left == right) return true;
        if (!left.is_object() || !right.is_object()) return false;
        Rotation a, b;
        if (!a.from_json(left) || !b.from_json(right)) return false;
        constexpr double tolerance = 8 * std::numeric_limits<double>::epsilon();
        if (!std::isfinite(a.a) || !std::isfinite(b.a)
            || std::abs(a.a - b.a) > tolerance * std::max(std::abs(a.a), std::abs(b.a))) return false;
        const double length_a = std::hypot(a.v.x, a.v.y, a.v.z);
        const double length_b = std::hypot(b.v.x, b.v.y, b.v.z);
        if (!(length_a > 0) || !(length_b > 0)
            || !std::isfinite(length_a) || !std::isfinite(length_b)) return false;
        // Axis length does not affect rotation; allow only floating-point roundoff.
        return std::abs(a.v.x / length_a - b.v.x / length_b) <= tolerance
            && std::abs(a.v.y / length_a - b.v.y / length_b) <= tolerance
            && std::abs(a.v.z / length_a - b.v.z / length_b) <= tolerance;
    }

    void save_precision(json& record)
    {
        // Coordinates, planes, motion, epochs, and orbital/rotation periods retain every digit.
        for (const char* key : {"absolute_magnitude", "apparent_magnitude", "BV_color", "UB_color",
            "RI_color", "VR_color", "temperature", "albedo", "oblateness", "opposition_surge",
            "has_water", "ring_mean_opacity", "plant_trunk_height", "plant_trunk_width",
            "plant_crown_size", "plant_crown_oblateness", "veg_min_temp", "veg_max_temp"})
        {
            auto value = record.find(key);
            if (std::strcmp(key, "BV_color") == 0 && record.value("is_bv_observed", false)) continue;
            // Terrain thresholds control geographic area nonlinearly. Inferred waterlines
            // retain their exact float so their saved volume/coverage diagnostics stay aligned.
            if (std::strcmp(key, "has_water") == 0 && record.contains("surface_water_model")) continue;
            // Preserve the link between a spectral estimate and its photometric indices.
            if ((std::strcmp(key, "BV_color") == 0 || std::strcmp(key, "VR_color") == 0)
                && record.contains("giant_color_model")) continue;
            if (value == record.end() || !value->is_number_float()) continue;
            const double original = value->get<double>();
            if (!std::isfinite(original) || std::abs(original) > 1e12) continue;
            // Keep tiny nonzero quantities instead of rounding them to zero.
            const double scale = original && std::abs(original) < .001
                ? std::pow(10.0, 3 - std::floor(std::log10(std::abs(original)))) : 1000;
            if (std::isfinite(scale) && std::isfinite(original * scale)) *value = std::round(original * scale) / scale;
        }
        auto atmosphere = record.find("atmosphere");
        if (atmosphere == record.end() || !atmosphere->is_object()) return;
        auto composition = atmosphere->find("composition");
        if (composition == atmosphere->end() || !composition->is_object()) return;
        for (auto& gas : *composition)
        {
            if (!gas.is_number()) continue;
            const double original = gas.get<double>();
            if (!std::isfinite(original) || original == 0) continue;
            // Decimal formatting also handles trace fractions below the normal double range.
            std::ostringstream rounded;
            rounded.imbue(std::locale::classic());
            rounded << std::scientific << std::setprecision(3) << original;
            gas = json::parse(rounded.str());
        }
    }

    bool compact_save(const json& document)
    {
        return document.is_object() && document.contains("v") && document.at("v").is_number_integer();
    }

    void validate_save_header(const json& document)
    {
        if (document.at("v") != 2 || !document.contains("d") || !document.at("d").is_object()
            || !document.contains("b") || !document.at("b").is_array()
            || !document.contains("o") || !document.at("o").is_object())
            throw std::runtime_error("Invalid compact universe header");
    }
}

json Serialization::compact_record(json record, SaveContext& context)
{
    SaveModels::compact(record);
    json& header = context.header;
    const int cls = record.at("typeclass").get<int>();
    const std::string cls_key = std::to_string(cls);
    if (!header.contains("v")) header = {{"v", 2}, {"d", json::object()}, {"b", json::array()}};
    if (!header.at("d").contains(cls_key))
    {
        json defaults = save_defaults(cls);
        for (const char* key : {"user_added", "distance_known", "lock_system_plane"})
            if (record.contains(key)) defaults[key] = record[key];
        if (record.contains("location") && record["location"].is_object()
            && record["location"].contains("galactic_center"))
            defaults["location"]["galactic_center"] = record["location"]["galactic_center"];
        if (cls == class_planet || cls == class_moon)
            defaults["atmosphere"] = {{"pressure_supplied", false}, {"surface_pressure", 0.0}};
        header["d"][cls_key] = std::move(defaults);
    }
    if ((cls == class_planet || cls == class_moon) && !record.contains("atmosphere")) record["atmosphere"] = nullptr;
    retain_published_inputs(record);
    record.erase("wd_color_profile");       // Derived from the retained WD color/atmosphere inputs.
    if (record.value("!origname", std::string()) == record.value("!name", std::string())) record.erase("!origname");
    if (record.contains("orbit") && record.value("!origcenname", std::string())
        == record["orbit"].value("center_name", std::string())) record.erase("!origcenname");
    const bool fictional = cls == class_star && record.contains("fictional_origin") && record["fictional_origin"].is_object();
    if (cls == class_star)
    {
        record.erase("transparent_clouds");
        record.erase("fictitious_map_height");
    }
    if (fictional)
    {
        auto& origin = record["fictional_origin"];
        record["fic"] = 1;
        if (!record.value("is_faved", false)) record.erase("is_faved");
        if (origin.contains("motion") && origin["motion"].is_object())
        {
            auto& motion = origin["motion"];
            if (motion.value("model", std::string()) == "galactic_velocity_ellipsoid_v1") motion.erase("model");
            if (motion.value("reference", std::string()) == "stationary_galaxy_center") motion.erase("reference");
        }
        if (origin.contains("batch") && origin["batch"].is_object())
        {
            auto& batches = header["b"];
            auto found = std::find(batches.begin(), batches.end(), origin["batch"]);
            if (found == batches.end())
            {
                batches.push_back(origin["batch"]);
                origin["batch"] = batches.size() - 1;
            }
            else origin["batch"] = std::distance(batches.begin(), found);
        }
        const std::string id = origin.value("id", std::string());
        const auto colon = id.rfind(':');
        if (colon != std::string::npos && origin.contains("component") && record.contains("stellar_system"))
        {
            const json implied = {{"system", id.substr(0, colon)}, {"slot", origin["component"]}, {"label", record.at("!name")}};
            if (record["stellar_system"] == implied) record.erase("stellar_system");
        }
        if (origin.value("designation", std::string()) == record.at("!name")) origin.erase("designation");
        for (const char* key : {"anchor", "cluster"})
            if (origin.contains(key) && (origin[key] == false || origin[key] == 0)) origin.erase(key);
        if (record.contains("stellar_metallicity"))
        {
            auto& metal = record["stellar_metallicity"];
            metal.erase("error_upper_dex");
            metal.erase("error_lower_dex");
            if (metal.value("source", std::string()) == "fictional population model v1") metal.erase("source");
            const std::string ratio = metal.value("ratio", std::string());
            if (ratio == "[Fe/H]" || ratio == "[M/H]") metal["ratio"] = ratio == "[Fe/H]" ? 1 : 2;
            if (metal.contains("value_dex") && metal["value_dex"].is_number())
                metal["value_dex"] = std::round(metal["value_dex"].get<double>() * 1000) / 1000;
        }
    }
    if (record.contains("stellar_metallicity") && record["stellar_metallicity"].is_object())
    {
        auto& metal = record["stellar_metallicity"];
        const std::string ratio = metal.value("ratio", json()).is_string()
            ? metal["ratio"].get<std::string>() : std::string();
        if (ratio == "[Fe/H]" || ratio == "[M/H]") metal["ratio"] = ratio == "[Fe/H]" ? 1 : 2;
        for (const char* key : {"error_upper_dex", "error_lower_dex", "ratio", "source"})
            if (metal.contains(key) && (metal[key].is_null() || metal[key] == "")) metal.erase(key);
    }
    if (record.contains("orbit") && record["orbit"].is_object())
    {
        if (!header.contains("q")) { Orbit defaults; header["q"] = defaults.to_json(); }
        save_prune(record["orbit"], header["q"]);
    }
    save_precision(record);
    save_prune(record, header["d"][cls_key]);
    record["typeclass"] = cls;
    json packed = save_aliases(std::move(record), false);
    if (packed.contains("l") && packed["l"].is_object())
    {
        for (const char* key : {"gc", "s", "sp", "op", "ep"})
        {
            auto value = packed["l"].find(key);
            if (value == packed["l"].end() || (!value->is_object() && !value->is_array())) continue;
            if (!header.contains("p")) header["p"] = json::array();
            const std::string signature = value->dump();
            auto found = context.frames.find(signature);
            if (found == context.frames.end())
            {
                const size_t index = header["p"].size();
                context.frames.emplace(signature, index);
                header["p"].push_back(std::move(*value));
                *value = index;
            }
            else *value = found->second;
        }
    }
    return packed;
}

json Serialization::expand_record(const json& packed, const json& header)
{
    if (!packed.is_object()) throw std::runtime_error("Invalid compact universe record");
    json resolved = packed;
    if (resolved.contains("l") && resolved["l"].is_object())
    {
        for (const char* key : {"gc", "s", "sp", "op", "ep"})
        {
            auto value = resolved["l"].find(key);
            if (value == resolved["l"].end() || !value->is_number_integer()) continue;
            const auto index = value->get<int64_t>();
            if (!header.contains("p") || !header["p"].is_array() || index < 0
                || static_cast<uint64_t>(index) >= header["p"].size())
                throw std::runtime_error("Invalid spatial frame reference");
            *value = header["p"].at(static_cast<size_t>(index));
            if (!value->is_object() && !value->is_array()) throw std::runtime_error("Invalid spatial frame");
        }
    }
    json record = save_aliases(std::move(resolved), true);
    const int cls = record.at("typeclass").get<int>();
    const auto& defaults = header.at("d").at(std::to_string(cls));
    if (!defaults.is_object() || defaults.value("typeclass", -1) != cls)
        throw std::runtime_error("Invalid class defaults");
    save_merge(record, defaults);
    if (record.contains("orbit") && record["orbit"].is_object() && header.contains("q"))
    {
        if (!header["q"].is_object()) throw std::runtime_error("Invalid orbit defaults");
        save_merge(record["orbit"], header["q"]);
    }
    if (record.value("!origname", std::string()).empty()) record["!origname"] = record.at("!name");
    if (record.contains("orbit") && record.value("!origcenname", std::string()).empty())
        record["!origcenname"] = record["orbit"].value("center_name", std::string());
    if (record.value("fic", 0) == 1)
    {
        auto& origin = record["fictional_origin"];
        if (!origin.is_object()) throw std::runtime_error("Invalid fictional origin");
        if (origin.contains("batch") && origin["batch"].is_number_integer())
        {
            const auto index = origin["batch"].get<int64_t>();
            if (index < 0 || static_cast<uint64_t>(index) >= header.at("b").size())
                throw std::runtime_error("Invalid fictional batch reference");
            origin["batch"] = header.at("b").at(static_cast<size_t>(index));
        }
        if (origin.contains("motion") && origin["motion"].is_object())
        {
            auto& motion = origin["motion"];
            if (!motion.contains("model")) motion["model"] = "galactic_velocity_ellipsoid_v1";
            if (!motion.contains("reference")) motion["reference"] = "stationary_galaxy_center";
        }
        if (!origin.contains("anchor")) origin["anchor"] = false;
        if (!origin.contains("cluster")) origin["cluster"] = 0;
        if (!origin.contains("designation")) origin["designation"] = record.at("!name");
        const std::string id = origin.value("id", std::string());
        const auto colon = id.rfind(':');
        if (!record.contains("stellar_system") && colon != std::string::npos && origin.contains("component"))
            record["stellar_system"] = {{"system", id.substr(0, colon)}, {"slot", origin["component"]}, {"label", record.at("!name")}};
        if (record.contains("stellar_metallicity"))
        {
            auto& metal = record["stellar_metallicity"];
            if (metal.contains("ratio") && metal["ratio"].is_number_integer())
            {
                const int code = metal["ratio"].get<int>();
                if (code != 1 && code != 2) throw std::runtime_error("Unknown metallicity ratio code");
                metal["ratio"] = code == 1 ? "[Fe/H]" : "[M/H]";
            }
            if (!metal.contains("source")) metal["source"] = "fictional population model v1";
        }
        record.erase("fic");
    }
    if (record.contains("stellar_metallicity") && record["stellar_metallicity"].is_object())
    {
        auto& metal = record["stellar_metallicity"];
        if (metal.contains("ratio") && metal["ratio"].is_number_integer())
        {
            const int code = metal["ratio"].get<int>();
            if (code != 1 && code != 2) throw std::runtime_error("Unknown metallicity ratio code");
            metal["ratio"] = code == 1 ? "[Fe/H]" : "[M/H]";
        }
    }
    return record;
}

json Serialization::compact_document(json records)
{
    if (records.is_null()) return records;
    SaveContext context;
    for (auto& record : records) record = compact_record(std::move(record), context);
    json& header = context.header;
    if (header.is_null()) header = {{"v", 2}, {"d", json::object()}, {"b", json::array()}};
    header["o"] = std::move(records);
    return std::move(context.header);
}

json Serialization::output_record(json record)
{
    SaveModels::compact(record);
    const int cls = record.at("typeclass").get<int>();
    const bool stellar = cls == class_star;
    const bool fictional = stellar && (record.value("fic", 0) == 1
        || (record.contains("fictional_origin") && record["fictional_origin"].is_object()));
    save_precision(record);
    record.erase("home_world");
    record.erase("space_velocity");
    retain_published_inputs(record);
    for (const char* key : {"precession", "RI_color", "VR_color", "equinox", "oblateness", "parallax", "rnd_seed"})
    {
        if (record.value(key, 0.0) == 0) record.erase(key);
    }
    if (cls == class_planet || cls == class_moon)
    {
        const bool water = record.value("has_water", 0.0) != 0;
        for (const char* key : {"vegetation_r", "vegetation_g", "vegetation_b",
            "plant_trunk_height", "plant_trunk_width", "plant_crown_size", "plant_crown_oblateness"})
        {
            if (!water || record.value(key, 0.0) == 0) record.erase(key);
        }
    }
    if (record.contains("orbit") && record["orbit"].is_object()
        && record["orbit"].value("period", 0.0) > 0
        && record.contains("sidereal_rotational_period")
        && record["sidereal_rotational_period"] == record["orbit"]["period"])
    {
        record["sidereal_rotational_period"] = "tidal";
    }
    if (record.contains("location") && record["location"].is_object())
    {
        auto& location = record["location"];
        const json zero = {{"x", 0}, {"y", 0}, {"z", 0}};
        if (location.contains("local_position") && location["local_position"] == zero) location.erase("local_position");
        // Compare the planes before removing either link in the inheritance chain.
        if (location.contains("equatorial_plane") && location.contains("orbital_plane")
            && same_saved_plane(location["equatorial_plane"], location["orbital_plane"])) location.erase("equatorial_plane");
        if (location.contains("orbital_plane") && location.contains("local_system_plane")
            && same_saved_plane(location["orbital_plane"], location["local_system_plane"])) location.erase("orbital_plane");
    }
    if (record.contains("stellar_system") && record["stellar_system"].is_object()) record["stellar_system"].erase("slot");
    for (const char* key : {"known_poles", "rot_axis_known", "is_faved"})
        if (!record.value(key, false)) record.erase(key);
    if (record.contains("orbit_center_codes") && record["orbit_center_codes"].empty()) record.erase("orbit_center_codes");
    if ((cls != class_planet && cls != class_moon)
        || uses_gaseous_map(static_cast<cel_obj_type>(record.value("type", 0)))) record.erase("transparent_clouds");
    if (stellar)
    {
        const std::string spectral = record.value("spectral_type", std::string());
        const bool wd = (!spectral.empty() && spectral.front() == 'D') || spectral.compare(0, 2, "WD") == 0
            || !record.value("WD", std::string()).empty() || !record.value("gaia_wd_name", std::string()).empty();
        const auto blank = [&](const char* key)
        {
            auto field = record.find(key);
            if (field == record.end()) return true;
            if (field->is_string()) return field->get_ref<const std::string&>().find_first_not_of(" \t\r\n") == std::string::npos;
            return field->is_null() || (field->is_number() && field->get<double>() <= 0);
        };
        for (const char* key : {"HD", "HR", "HIP", "SAO", "SB9", "CCDM", "WD", "Bayer", "Flamsteed",
            "Gliese", "FlamsteedNo", "GouldNo", "Gouldcons", "constellation", "catalog_aliases"})
            if (fictional || blank(key)) record.erase(key);
        if (fictional || record.value("BayerGrkno", -1) < 0
            || (blank("Bayer") && blank("constellation"))) record.erase("BayerGrkno");
        if (fictional || blank("Bonn_survey") || blank("Bonn_survey_sequential"))
            for (const char* key : {"Bonn_survey", "Bonn_survey_sign", "Bonn_survey_declination", "Bonn_survey_sequential"}) record.erase(key);
        const bool gaia = !fictional && record.value("gaia_source_id", uint64_t(0)) != 0;
        for (auto field = record.begin(); field != record.end();)
        {
            const bool gaia_field = field.key().compare(0, 5, "gaia_") == 0;
            const bool wd_field = field.key().compare(0, 3, "wd_") == 0 || field.key() == "WD" || field.key() == "gaia_wd_name";
            if ((!gaia && gaia_field) || (!wd && wd_field)) field = record.erase(field);
            else ++field;
        }
        if (wd && record.contains("wd_color_profile"))
        {
            const auto& profile = record["wd_color_profile"];
            if (fictional && profile.value("available", false) && profile.contains("linear_rgb"))
            {
                const auto& linear = profile.at("linear_rgb");
                const RGB3 rgb = wd_srgb_from_linear(Color(linear.at(0).get<double>(), linear.at(1).get<double>(), linear.at(2).get<double>()));
                record["wd_color_valid"] = true;
                record["wd_color_rgb"] = {rgb.r, rgb.g, rgb.b};
                record["wd_color_source"] = profile.value("source", std::string());
            }
        }
        record.erase("wd_color_profile");
        if (fictional || record.value("user_added", false))
        {
            record.erase("apparent_magnitude");
            record.erase("apparent_magnitude_estimated");
        }
        if (fictional)
        {
            record["fic"] = 1;
            record.erase("rot_heliocen_incl");
            record.erase("rot_heliocen_node");
            const auto& origin = record["fictional_origin"];
            if (origin.is_object() && origin.contains("designation") && origin["designation"].is_string()
                && !origin["designation"].get_ref<const std::string&>().empty()) record["!origname"] = origin["designation"];
            if (origin.is_object() && origin.contains("motion") && origin["motion"].is_object()
                && origin["motion"].contains("epoch_position_m") && record.contains("location"))
            {
                record["location"]["system_center"] = origin["motion"]["epoch_position_m"];
            }
            if (record.contains("stellar_metallicity") && record["stellar_metallicity"].is_object())
            {
                auto& metal = record["stellar_metallicity"];
                if (metal.value("source", std::string()) == "fictional population model v1") metal.erase("source");
                metal.erase("error_upper_dex");
                metal.erase("error_lower_dex");
                if (metal.contains("value_dex") && metal["value_dex"].is_number())
                    metal["value_dex"] = std::round(metal["value_dex"].get<double>() * 1000) / 1000;
            }
            if (record.contains("stellar_rotation") && record["stellar_rotation"].is_object())
            {
                auto& rotation = record["stellar_rotation"];
                if (rotation.value("source", std::string()).compare(0, 26, "fictional population model") == 0)
                    rotation.erase("source");
            }
        }
    }
    record.erase("fictional_origin");
    return readable_aliases(std::move(record), false);
}

json Serialization::expand_output_record(json record)
{
    // The class key distinguishes this format from descriptive legacy object records.
    if (!record.is_object() || !record.contains("cls") || record.contains("typeclass")) return record;
    record = readable_aliases(std::move(record), true);
    for (const char* key : {"precession", "RI_color", "VR_color", "equinox", "oblateness", "rnd_seed"})
    {
        if (!record.contains(key)) record[key] = 0;
    }
    const int cls = record.value("typeclass", 0);
    if (cls == class_planet || cls == class_moon)
    {
        for (const char* key : {"vegetation_r", "vegetation_g", "vegetation_b",
            "plant_trunk_height", "plant_trunk_width", "plant_crown_size", "plant_crown_oblateness"})
        {
            if (!record.contains(key)) record[key] = 0;
        }
    }
    if (record.contains("location") && record["location"].is_object())
    {
        auto& location = record["location"];
        if (!location.contains("local_position")) location["local_position"] = {{"x", 0}, {"y", 0}, {"z", 0}};
        if (!location.contains("orbital_plane") && location.contains("local_system_plane"))
            location["orbital_plane"] = location["local_system_plane"];
        if (!location.contains("equatorial_plane") && location.contains("orbital_plane"))
            location["equatorial_plane"] = location["orbital_plane"];
    }
    if (record.value("typeclass", 0) == class_star)
    {
        if (!record.contains("parallax")) record["parallax"] = 0;
        const json defaults = save_defaults(class_star);
        for (const char* key : {"HD", "HR", "HIP", "SAO", "SB9", "CCDM", "WD", "Bayer", "Flamsteed", "Gliese",
            "BayerGrkno", "FlamsteedNo", "constellation", "Bonn_survey", "Bonn_survey_sign", "Bonn_survey_declination",
            "Bonn_survey_sequential", "gaia_source_id", "gaia_wd_name", "gaia_g_magnitude", "known_poles", "rot_axis_known"})
            if (!record.contains(key) && defaults.contains(key)) record[key] = defaults[key];
    }
    return record;
}

json Serialization::expand_document(json document)
{
    if (!compact_save(document))
    {
        if (document.is_object())
            for (auto& record : document) record = expand_output_record(std::move(record));
        return document;
    }
    validate_save_header(document);
    json records = json::object();
    for (auto item = document["o"].begin(); item != document["o"].end(); ++item)
        records[item.key()] = expand_record(item.value(), document);
    return records;
}

static bool save_object_record(CelestialObject* cel, json& allobjs, const std::string& key, Serialization::SaveContext* context = nullptr)
{
    Star *s;

    const char* l = key.c_str();

    switch (cel->typeclass())
    {
        case class_galaxy:
        allobjs[l] = ((Galaxy*)cel)->to_json();
        break;

        case class_star:
        s = (Star*)cel;
        s->gotta_be_named_something();                            // I am sick of these massive-flaring stars with no massive-flaring names!
        allobjs[l] = s->to_json();
        if (!allobjs[l].contains("stellar_age") && s->fictional_origin.is_object()
            && s->fictional_origin.contains("age_gyr")) allobjs[l]["stellar_age"] = s->age_diagnostics();
        break;

        case class_planet:
        allobjs[l] = ((Planet*)cel)->to_json();
        break;

        case class_moon:
        allobjs[l] = ((Moon*)cel)->to_json();
        break;

        case class_comet:
        allobjs[l] = ((Comet*)cel)->to_json();
        break;

        case class_satellite:
        allobjs[l] = ((Satellite*)cel)->to_json();
        break;

        default:
        std::cerr << "Attempted to save CelestialObject " << cel->name << " of blank or unknown type class." << std::endl;
    }

    if (context) allobjs[key] = Serialization::compact_record(std::move(allobjs[key]), *context);
    return true;
}

bool Serialization::save_one(std::fstream& fs, CelestialObject* cel, json& allobjs)
{
    return save_object_record(cel, allobjs, serialized_object_key(cel));
}

json Serialization::snapshot(CelestialObject **cels, bool oe, const SnapshotObserver& observer)
{
    int i;
    json allobjs;
    std::unordered_map<std::string, CelestialObject*> last_writer;
    std::set<std::string> captured_keys;
    const auto save = [&](CelestialObject* object, bool ancestor = false)
    {
        if (!oe || (!ancestor && last_writer.empty()))
        {
            const std::string key = serialized_object_key(object);
            save_object_record(object, allobjs, key);
            captured_keys.insert(key);
            if (observer) observer(object, key);
            return;
        }
        const std::string key = serialized_object_key(object);
        auto previous = last_writer.find(key);
        if (previous != last_writer.end() && previous->second == object) return;
        save_object_record(object, allobjs, key);
        captured_keys.insert(key);
        if (observer) observer(object, key);
        if (ancestor || previous != last_writer.end()) last_writer[key] = object;
    };
    for (i = 0; cels[i]; ++i)
    {
        captured_keys.clear();
        capture_access([&]()
        {
            if (cels[i]->deleted) return;
            if (oe && !cels[i]->user_edited && !cels[i]->user_added) return;

            save(cels[i]);
            if (oe && cels[i]->orbit && cels[i]->orbit->center && !cels[i]->orbit->center->user_added)
            {
                CelestialObject *cen = cels[i]->orbit->center;
                while (1)
                {
                    save(cen, true);
                    if (!cen->orbit) break;
                    if (!cen->orbit->center) break;
                    cen = cen->orbit->center;
                }
            }
        });
        // Normalize detached JSON after releasing the catalog lock.
        for (const auto& key : captured_keys) allobjs[key] = output_record(std::move(allobjs[key]));
        save_progress_advance();
    }

    return allobjs;
}

bool Serialization::save_all(std::fstream& fs, CelestialObject **cels, bool oe)
{
    try
    {
        fs << std::setw(4) << snapshot(cels, oe);
        return fs.good();
    }
    catch (...)
    {
        std::cerr << "FAILED to save universe file." << std::endl;
        return false;
    }
}

namespace
{
    BackgroundFile universe_writer;
}

bool Serialization::save_file(const std::string& path, CelestialObject **objects, bool oe, bool background)
{
    if (!background)
    {
        std::fstream stream(path, std::ios::out | std::ios::trunc);
        const bool ok = stream && save_all(stream, objects, oe);
        stream.close();
        return ok && !stream.fail();
    }
    return universe_writer.submit([&]()
    {
        const auto destination = std::filesystem::absolute(std::filesystem::u8path(path));
        json document = snapshot(objects, oe);
        return [destination, document = std::move(document)]()
        {
            return publish_file(destination, [&](std::ostream& stream)
            {
                stream << std::setw(4) << document;
                return stream.good();
            });
        };
    });
}

bool Serialization::finish_file_saves()
{
    const bool universe_ok = universe_writer.finish();
    const bool regions_ok = finish_region_saves();
    return universe_ok && regions_ok;
}

namespace
{
    struct UniverseRecordDeleter
    {
        void operator()(CelestialObject* object) const
        {
            if (!object) return;
            // Orbit ownership differs between subclasses; clear it before their destructors run.
            delete object->orbit;
            object->orbit = nullptr;
            delete object;
        }
    };
    using UniverseRecord = std::unique_ptr<CelestialObject, UniverseRecordDeleter>;

    bool read_universe_record(CelestialObject* object, const json& record)
    {
        switch (object->typeclass())
        {
            case class_galaxy: return static_cast<Galaxy*>(object)->from_json(record);
            case class_star: return static_cast<Star*>(object)->from_json(record);
            case class_planet: return static_cast<Planet*>(object)->from_json(record);
            case class_moon: return static_cast<Moon*>(object)->from_json(record);
            case class_comet: return static_cast<Comet*>(object)->from_json(record);
            case class_satellite: return static_cast<Satellite*>(object)->from_json(record);
            default: return false;
        }
    }

    UniverseRecord make_universe_object(int object_class)
    {
        switch (object_class)
        {
            case class_galaxy: return UniverseRecord(new Galaxy());
            case class_star: return UniverseRecord(new Star());
            case class_planet: return UniverseRecord(new Planet());
            case class_moon: return UniverseRecord(new Moon());
            case class_comet: return UniverseRecord(new Comet());
            case class_satellite: return UniverseRecord(new Satellite());
            default: throw std::runtime_error("Unknown object class");
        }
    }

    class SavedOrbitIdentityIndex
    {
        using Objects = std::set<CelestialObject*>;
        using BodyKey = std::tuple<cel_obj_class, CelestialObject*, std::string>;
        std::map<std::string, Objects> exact_hosts, folded_hosts;
        std::map<BodyKey, Objects> bodies, catalog_letters;

        static std::vector<std::string> aliases(CelestialObject* object)
        {
            std::vector<std::string> result = {object->name, object->origname};
            if (object->typeclass() == class_star)
            {
                const auto* star = static_cast<Star*>(object);
                result.insert(result.end(), star->catalog_aliases.begin(), star->catalog_aliases.end());
                for (const std::string& name : {star->local_name, std::string(star->Bayer),
                    std::string(star->Flamsteed), std::string(star->Gliese)}) result.push_back(name);
                if (star->HD) result.push_back("HD " + std::to_string(star->HD));
                if (star->HIP) result.push_back("HIP " + std::to_string(star->HIP));
            }
            else if (object->typeclass() == class_planet || object->typeclass() == class_moon)
            {
                const auto* planet = static_cast<Planet*>(object);
                result.push_back(planet->catalog_designation);
                result.push_back(planet->display_designation);
            }
            return result;
        }

        static bool designation(const std::string& name, std::string& host, std::string& letter)
        {
            const std::string text = trim(name);
            if (text.size() < 3 || text.back() < 'b' || text.back() > 'z'
                || !std::isspace(static_cast<unsigned char>(text[text.size() - 2]))) return false;
            host = trim(text.substr(0, text.size() - 1));
            letter = text.back();
            return !host.empty();
        }

        static CelestialObject* unique(const Objects& candidates, const std::string& identity)
        {
            if (candidates.size() > 1) throw std::runtime_error("Ambiguous saved object identity: " + identity);
            return candidates.empty() ? nullptr : *candidates.begin();
        }

    public:
        SavedOrbitIdentityIndex(CelestialObject** objects, unsigned int count)
        {
            Objects parents;
            for (unsigned int i = 0; i < count; ++i)
                if (!objects[i]->deleted && (objects[i]->typeclass() == class_planet || objects[i]->typeclass() == class_moon)
                    && objects[i]->orbit && objects[i]->orbit->center) parents.insert(objects[i]->orbit->center);
            for (auto* parent : parents)
                for (const auto& name : aliases(parent))
                    if (!name.empty())
                    {
                        exact_hosts[name].insert(parent);
                        folded_hosts[stellar_alias_key(name)].insert(parent);
                    }
            // Keep only relevant host keys, while recording collisions with other live objects.
            for (unsigned int i = 0; i < count; ++i)
            {
                auto* object = objects[i];
                if (object->deleted || parents.count(object)) continue;
                for (const auto& name : aliases(object))
                {
                    const auto found = folded_hosts.find(stellar_alias_key(name));
                    if (found == folded_hosts.end()) continue;
                    found->second.insert(object);
                    exact_hosts[name].insert(object);
                }
            }
            for (unsigned int i = 0; i < count; ++i)
            {
                auto* object = objects[i];
                const auto cls = object->typeclass();
                if (object->deleted || (cls != class_planet && cls != class_moon) || !object->orbit || !object->orbit->center) continue;
                auto* parent = object->orbit->center;
                for (const auto& name : aliases(object))
                {
                    if (name.empty()) continue;
                    bodies[{cls, parent, trim(name)}].insert(object);
                    std::string prefix, letter;
                    if (cls != class_planet || !designation(name, prefix, letter)) continue;
                    const auto found = folded_hosts.find(stellar_alias_key(prefix));
                    if (found != folded_hosts.end() && found->second.count(parent))
                        catalog_letters[{cls, parent, letter}].insert(object);
                }
            }
        }

        CelestialObject* host(const std::string& name, cel_obj_class child) const
        {
            const auto exact = exact_hosts.find(name);
            const auto folded = folded_hosts.find(stellar_alias_key(name));
            const Objects* source = exact != exact_hosts.end() ? &exact->second
                : folded != folded_hosts.end() ? &folded->second : nullptr;
            Objects candidates;
            if (source)
                for (auto* object : *source)
                {
                    const auto cls = object->typeclass();
                    if (cls == class_star || (child == class_moon && (cls == class_planet || cls == class_moon)))
                        candidates.insert(object);
                }
            if (!candidates.empty()) return unique(candidates, name);
            std::string prefix, letter;
            if (child == class_moon && designation(name, prefix, letter))
            {
                auto* parent = host(prefix, class_planet);
                const auto found = catalog_letters.find({class_planet, parent, letter});
                if (parent && found != catalog_letters.end()) return unique(found->second, name);
            }
            return nullptr;
        }

        CelestialObject* match(cel_obj_class cls, const std::string& original, const std::string& center) const
        {
            auto* parent = host(center, cls);
            if (!parent) return nullptr;
            Objects matches;
            const auto named = bodies.find({cls, parent, trim(original)});
            if (named != bodies.end()) return unique(named->second, original + " around " + center);
            std::string prefix, letter;
            if (cls == class_planet && designation(original, prefix, letter) && host(prefix, cls) == parent)
            {
                const auto catalog = catalog_letters.find({cls, parent, letter});
                if (catalog != catalog_letters.end()) matches.insert(catalog->second.begin(), catalog->second.end());
            }
            return unique(matches, original + " around " + center);
        }
    };
}

bool Serialization::load_all(std::fstream& fs, CelestialObject **cels, unsigned int max, bool aua)
{
    try
    {
        json document;
        fs >> document;
        return load_document(std::move(document), cels, max, aua);
    }
    catch (const std::exception& error)
    {
        std::cerr << "Universe import failed: " << error.what() << std::endl;
        return false;
    }
}

bool Serialization::load_document(json allobj, CelestialObject **cels, unsigned int max, bool aua,
    bool use_published_orbits, const std::string& source, UniverseLoadProgress* progress)
{
    try
    {
        normalize_uncertain_numbers(allobj);
        if (!cels || !max) throw std::runtime_error("Invalid universe storage");
        // Older empty saves contain null instead of an empty object.
        if (allobj.is_null()) return true;
        if (!allobj.is_object()) throw std::runtime_error("Universe root must be an object");
        const bool compact = compact_save(allobj);
        if (compact) validate_save_header(allobj);
        json& records = compact ? allobj.at("o") : allobj;
        unsigned int count = 0;
        while (count < max && cels[count]) ++count;
        if (count == max) throw std::runtime_error("Universe storage has no terminating slot");
        ncelobjs = count;

        struct PendingRecord
        {
            json data;
            UniverseRecord parsed;
            CelestialObject* target = nullptr;
            CelestialObject* parent = nullptr;
            int index = -1;
        };
        std::vector<PendingRecord> pending;
        pending.reserve(records.size());
        using Identity = std::tuple<cel_obj_class, std::string, std::string>;
        std::map<Identity, CelestialObject*> identities;
        for (unsigned int i = 0; i < count; ++i)
            identities.emplace(Identity(cels[i]->typeclass(), cels[i]->origname, cels[i]->origcenname), cels[i]);
        std::map<std::string, CelestialObject*> fictional_ids;
        for (unsigned int i = 0; i < count; ++i)
        {
            if (cels[i]->typeclass() != class_star) continue;
            const auto& origin = static_cast<Star*>(cels[i])->fictional_origin;
            if (origin.is_object() && origin.contains("id")) fictional_ids[origin.at("id")] = cels[i];
        }
        std::map<CelestialObject*, int> existing_indices;
        for (unsigned int i = 0; i < count; ++i) existing_indices[cels[i]] = i;
        const SavedOrbitIdentityIndex orbit_identities(cels, count);
        std::set<std::string> imported_fictional_ids;
        std::set<std::string> excluded_orbit_names;
        std::set<CelestialObject*> replacements;
        unsigned int additions = 0;

        // Parse every record before changing live objects. Their addresses remain stable on merge.
        const UniverseLoadRange decoding{progress, 34, 58};
        size_t decoded = 0;
        for (const auto& record : records.items())
        {
            decoding.report(decoded++, records.size());
            json data = compact ? expand_record(record.value(), allobj) : expand_output_record(record.value());
            if (!data.is_object() || !data.contains("!name") || !data.at("!name").is_string()
                || !data.contains("typeclass") || !data.at("typeclass").is_number_integer())
                throw std::runtime_error("Object record requires a name and an integer class");
            const std::string name = data.at("!name").get<std::string>();
            if (name.empty() || name.size() >= name_max_len || name.find('\0') != std::string::npos)
                throw std::runtime_error("Invalid object name");
            if (data.contains("orbit") && !data.at("orbit").is_object())
                throw std::runtime_error("Orbit must be an object");
            PendingRecord entry;
            entry.parsed = make_universe_object(data.at("typeclass").get<int>());
            if (!read_universe_record(entry.parsed.get(), data))
                throw std::runtime_error("Invalid object record");
            const cel_obj_class cls = entry.parsed->typeclass();
            const cel_obj_type type = entry.parsed->type;
            if ((cls == class_star && type != star) || (cls == class_galaxy && type != galaxy)
                || ((cls == class_planet || cls == class_moon)
                    && (type == star || type == galaxy || type == icy_tailed || type == artificial)))
                throw std::runtime_error("Object type conflicts with its class");
            if (entry.parsed->orbit && entry.parsed->orbit->center_name.empty())
                throw std::runtime_error("Orbit requires a parent name");
            const std::string original = data.value("!origname", name);
            const std::string center_name = data.value("!origcenname",
                entry.parsed->orbit ? entry.parsed->orbit->center_name : std::string());
            entry.parsed->origname = original;
            entry.parsed->origcenname = center_name;
            const auto match = identities.find(Identity(cls, original, center_name));
            const bool published_system = use_published_orbits && cls == class_planet && entry.parsed->orbit
                && (!entry.parsed->user_added || !static_cast<Planet*>(entry.parsed.get())->catalog_designation.empty())
                && (CatalogReader::is_82_eridani_alias(center_name)
                    || CatalogReader::is_82_eridani_alias(entry.parsed->orbit->center_name));
            if (published_system)
            {
                const int slot = CatalogReader::confirmed_82_eridani_orbit(*entry.parsed->orbit);
                if (slot < 0)
                {
                    excluded_orbit_names.insert(stellar_alias_key(name));
                    excluded_orbit_names.insert(stellar_alias_key(original));
                    continue;
                }
                entry.target = entry.parsed.get();
                for (unsigned int index = 0; index < count; ++index)
                {
                    auto* existing = cels[index];
                    if (existing->deleted || existing->typeclass() != class_planet || !existing->orbit
                        || !existing->orbit->center || existing->orbit->center->typeclass() != class_star) continue;
                    const auto* planet = static_cast<Planet*>(existing);
                    if ((planet->user_added && planet->catalog_designation.empty())
                        || !CatalogReader::is_82_eridani_host(*static_cast<Star*>(existing->orbit->center))
                        || CatalogReader::confirmed_82_eridani_orbit(*existing->orbit) != slot) continue;
                    entry.target = existing;
                    break;
                }
            }
            else
            {
                entry.target = match == identities.end() ? entry.parsed.get() : match->second;
                if (match == identities.end() && (cls == class_planet || cls == class_moon))
                {
                    if (auto* existing = orbit_identities.match(cls, original, center_name)) entry.target = existing;
                }
            }
            if (cls == class_star)
            {
                const auto& origin = static_cast<Star*>(entry.parsed.get())->fictional_origin;
                if (origin.is_object() && origin.contains("id"))
                {
                    if (!imported_fictional_ids.insert(origin.at("id")).second)
                        throw std::runtime_error("Duplicate fictional identity in universe file: "
                            + origin.at("id").get<std::string>() + " (" + name + ")");
                    const auto fictional = fictional_ids.find(origin.at("id"));
                    if (fictional == fictional_ids.end() && match != identities.end())
                        throw std::runtime_error("Fictional designation is already in use by a different object");
                    entry.target = fictional == fictional_ids.end() ? entry.parsed.get() : fictional->second;
                }
            }
            if (entry.target != entry.parsed.get())
            {
                if (!replacements.insert(entry.target).second)
                    throw std::runtime_error("Multiple records replace the same object");
                entry.index = existing_indices.at(entry.target);
                data["!origname"] = original;
                data["!origcenname"] = center_name;
                if (cls == class_planet || cls == class_moon)
                {
                    const auto* planet = static_cast<Planet*>(entry.target);
                    if (!data.contains("catalog_designation") && !planet->catalog_designation.empty())
                        data["catalog_designation"] = planet->catalog_designation;
                    if (!data.contains("display_designation") && !planet->display_designation.empty())
                        data["display_designation"] = planet->display_designation;
                    if (!data.contains("surface_geology") && planet->surface_geology.is_object())
                        data["surface_geology"] = planet->surface_geology;
                }
                entry.data = std::move(data);
            }
            else
            {
                ++additions;
                entry.data = nullptr;
            }
            pending.push_back(std::move(entry));
        }
        if (!excluded_orbit_names.empty())
        {
            const auto retain_names = [&](const CelestialObject& object)
            {
                excluded_orbit_names.erase(stellar_alias_key(object.name));
                excluded_orbit_names.erase(stellar_alias_key(object.origname));
            };
            for (const auto& entry : pending)
            {
                if (entry.parsed->typeclass() == class_planet && entry.parsed->orbit
                    && (CatalogReader::is_82_eridani_alias(entry.parsed->origcenname)
                        || CatalogReader::is_82_eridani_alias(entry.parsed->orbit->center_name)))
                {
                    retain_names(*entry.parsed);
                    if (entry.target != entry.parsed.get()) retain_names(*entry.target);
                }
            }
            size_t prior_count;
            do
            {
                prior_count = pending.size();
                pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const PendingRecord& entry)
                {
                    const auto* orbit = entry.parsed->orbit;
                    if (!orbit || !excluded_orbit_names.count(stellar_alias_key(orbit->center_name))) return false;
                    excluded_orbit_names.insert(stellar_alias_key(entry.parsed->name));
                    excluded_orbit_names.insert(stellar_alias_key(entry.parsed->origname));
                    if (entry.target == entry.parsed.get()) --additions;
                    else replacements.erase(entry.target);
                    return true;
                }), pending.end());
            } while (pending.size() < prior_count);
        }
        if (additions >= max - count) throw std::runtime_error("Universe object limit exceeded");
        decoding.report(decoded, records.size());

        std::map<std::string, std::vector<CelestialObject*>> names, exact_names;
        const auto add_name = [&](const std::string& name, CelestialObject* object)
        {
            if (!name.empty())
            {
                exact_names[name].push_back(object);
                names[stellar_alias_key(name)].push_back(object);
            }
        };
        for (unsigned int i = 0; i < count; ++i)
        {
            if (cels[i]->deleted && !replacements.count(cels[i])) continue;
            add_name(cels[i]->name, cels[i]);
            add_name(cels[i]->origname, cels[i]);
        }
        for (const auto& entry : pending)
        {
            add_name(entry.parsed->name, entry.target);
            add_name(entry.parsed->origname, entry.target);
            if (entry.parsed->typeclass() == class_star)
            {
                const Star* star = static_cast<Star*>(entry.parsed.get());
                for (const auto& alias : star->catalog_aliases) add_name(alias, entry.target);
                for (const std::string& alias : {star->local_name, std::string(star->Bayer),
                    std::string(star->Flamsteed), std::string(star->Gliese)}) add_name(alias, entry.target);
                if (star->HD) add_name("HD " + std::to_string(star->HD), entry.target);
                if (star->HIP) add_name("HIP " + std::to_string(star->HIP), entry.target);
            }
        }
        ExactStarSearchIndex lookup;
        CatalogReader catalogs;
        std::map<CelestialObject*, CelestialObject*> parents;
        const auto hierarchy_type = [](const CelestialObject* object)
        {
            // Unknown planetary surface codes do not change the body's place in the hierarchy.
            return object->typeclass() == class_planet || object->typeclass() == class_moon ? rocky : object->type;
        };
        const UniverseLoadRange resolving{progress, 58, 76};
        size_t resolved = 0;
        for (auto& entry : pending)
        {
            resolving.report(resolved++, pending.size());
            Orbit* orbit = entry.parsed->orbit ? entry.parsed->orbit : entry.target->orbit;
            if (!orbit) continue;
            const std::string& name = orbit->center_name;
            // Stellar component B and planet b can share a folded key. Preserve an exact spelling.
            const auto exact = exact_names.find(name);
            const auto found = names.find(stellar_alias_key(name));
            const auto* candidates = exact != exact_names.end() ? &exact->second
                : (found != names.end() ? &found->second : nullptr);
            if (candidates)
            {
                for (CelestialObject* candidate : *candidates)
                {
                    if (candidate == entry.target || !compare_types(hierarchy_type(candidate), hierarchy_type(entry.parsed.get()))) continue;
                    if (entry.parent && entry.parent != candidate)
                        throw std::runtime_error("Ambiguous orbit parent: " + name);
                    entry.parent = candidate;
                }
            }
            if (!entry.parent) entry.parent = orbit_identities.host(name, entry.parsed->typeclass());
            if (!entry.parent && cels == ::cels)
            {
                // Explicit saves can reference hosts omitted by deferred exoplanet loading.
                // Resolve aliases first, then import only the referenced host from local catalogs.
                entry.parent = catalogs.resolve_saved_host(name, max - additions, &lookup);
            }
            if (!entry.parent) throw std::runtime_error("Cannot resolve orbit parent: " + name);
            parents[entry.target] = entry.parent;
        }

        // Validate the proposed graph, including existing ancestors, before installing any links.
        std::set<CelestialObject*> checked;
        for (const auto& entry : pending)
        {
            std::set<CelestialObject*> path;
            CelestialObject* cursor = entry.target;
            while (cursor && !checked.count(cursor))
            {
                if (!path.insert(cursor).second) throw std::runtime_error("Circular orbit hierarchy");
                const auto next = parents.find(cursor);
                cursor = next != parents.end() ? next->second : (cursor->orbit ? cursor->orbit->center : nullptr);
            }
            checked.insert(path.begin(), path.end());
        }

        std::vector<int> loaded;
        resolving.report(resolved, pending.size());
        const UniverseLoadRange publishing{progress, 76, 86};
        for (auto& entry : pending)
        {
            publishing.report(loaded.size(), pending.size());
            const bool is_new = entry.target == entry.parsed.get();
            if (is_new)
            {
                entry.index = ncelobjs++;
                cels[entry.index] = entry.parsed.release();
                cels[ncelobjs] = nullptr;
            }
            else read_universe_record(entry.target, entry.data);
            CelestialObject* object = entry.target;
            if (object->source_universe.empty() && object->user_added) object->source_universe = source;
            object->deleted = false;
            object->user_edited = aua;
            object->estimated_poles = true;
            object->seqno = entry.index;
            object->namelen = strlen(object->name);
            if (object->orbit) object->orbit->center = entry.parent;
            object->cenobj = nullptr;
            if (object->typeclass() == class_moon) static_cast<Moon*>(object)->orbit_type = ot_equatorial;
            loaded.push_back(entry.index);
        }

        // All parents now exist, regardless of record order. Establish system roots before deriving locations.
        publishing.report(loaded.size(), pending.size());
        for (int index : loaded)
        {
            CelestialObject* object = cels[index];
            object->cenobj = object;
            while (object->cenobj->orbit && object->cenobj->orbit->center
                && object->cenobj->orbit->center->typeclass() != class_galaxy)
                object->cenobj = object->cenobj->orbit->center;
            if (object->typeclass() == class_star && object->cenobj->typeclass() == class_star)
            {
                Star* member = static_cast<Star*>(object);
                Star* root = static_cast<Star*>(object->cenobj);
                if (member->stellar_system.is_object() && root->stellar_system.is_object() &&
                    member->stellar_system.at("system") == root->stellar_system.at("system") &&
                    (!member->fictional_origin.is_object() || member != root || root->multisys))
                {
                    if (!root->multisys)
                    {
                        root->multisys = new StarMulti();
                        root->multisys->add_member(root, 'A');
                    }
                    const char slot = member->stellar_system.value("slot", static_cast<int>(
                        member == root ? 'A' : root->multisys->next_available()));
                    if (slot >= 'A' && slot <= 'Z') root->multisys->add_member(member, slot);
                }
            }
            if ((object->typeclass() == class_planet || object->typeclass() == class_moon)
                && !uses_rocky_map(object->type) && !uses_gaseous_map(object->type))
            {
                static_cast<Planet*>(object)->classify();
            }
            if (object->typeclass() == class_moon && object->user_added)
                static_cast<Moon*>(object)->enforce_orbit_clearance(true);
            if (object->typeclass() != class_planet) continue;
            static_cast<Planet*>(object)->refresh_host_display_designation();
        }
        std::set<CelestialObject*> updated;
        const UniverseLoadRange positioning{progress, 86, 92};
        size_t positioned = 0;
        for (int index : loaded)
        {
            positioning.report(positioned++, loaded.size());
            std::vector<CelestialObject*> path;
            CelestialObject* object = cels[index];
            while (object && updated.insert(object).second)
            {
                path.push_back(object);
                object = object->orbit ? object->orbit->center : nullptr;
            }
            for (auto it = path.rbegin(); it != path.rend(); ++it)
            {
                object = *it;
                const bool generated_frame = object->cenobj && object->cenobj->typeclass() == class_star
                    && static_cast<Star*>(object->cenobj)->has_fictional_motion;
                const double update_time = generated_frame ? simnow : J2000_TIME_T;
                switch (object->typeclass())
                {
                    case class_star: static_cast<Star*>(object)->update_location(update_time); break;

                    case class_planet: static_cast<Planet*>(object)->update_location(update_time); break;

                    case class_moon: static_cast<Moon*>(object)->update_location(update_time); break;
                    default: break;
                }
            }
        }
        for (int index : loaded)
        {
            if (cels[index]->typeclass() != class_star) continue;
            Star* star = static_cast<Star*>(cels[index]);
            if (!star->fictional_origin.is_object()) continue;
            favestars.erase(std::remove(favestars.begin(), favestars.end(), star), favestars.end());
            if (star->is_faved) favestars.push_back(star);
        }
        for (int index : loaded)
        {
            if (auto* planet = dynamic_cast<Planet*>(cels[index]))
            {
                SaveModels::restore(*planet);
                planet->ensure_vegetation_color();
            }
        }
        Planet::rebuild_host_statistics();
        positioning.report(positioned, loaded.size());
        std::lock_guard<std::mutex> lock(mtx);
        loading_msg = "Loaded " + std::to_string(loaded.size()) + " universe objects.";
        return true;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAILED to load universe: " << error.what() << std::endl;
        return false;
    }
    catch (...)
    {
        std::cerr << "FAILED to load universe: invalid object data." << std::endl;
        return false;
    }
}
