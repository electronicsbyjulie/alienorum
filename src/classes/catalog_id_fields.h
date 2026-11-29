#ifndef ALIENORUM_CATALOG_ID_FIELDS_H
#define ALIENORUM_CATALOG_ID_FIELDS_H

#include <string>
#include <string_view>
#include <utility>

namespace alienorum
{
    inline constexpr std::string_view catalog_id_marker = "\tAID1\t";

    inline std::pair<std::string_view, std::string_view> extended_catalog_ids(std::string_view row)
    {
        const auto marker = row.find(catalog_id_marker, 655);
        if (marker == std::string_view::npos) return {};
        row.remove_prefix(marker + catalog_id_marker.size());
        const auto separator = row.find('\t');
        if (separator == std::string_view::npos) return {};
        auto primary = row.substr(0, separator);
        row.remove_prefix(separator + 1);
        return {primary, row.substr(0, row.find_first_of("\t\r\n"))};
    }

    inline void append_extended_catalog_ids(std::string& row, std::string_view id, std::string_view parent)
    {
        if (id.size() <= 14 && parent.size() <= 14) return;
        if (row.size() < 655) row.resize(655, ' ');
        row += catalog_id_marker;
        if (id.size() > 14) row += id;
        row += '\t';
        if (parent.size() > 14) row += parent;
        row += '\t';
    }

    inline void erase_extended_catalog_ids(std::string& row)
    {
        const auto marker = row.find(catalog_id_marker, 655);
        if (marker == std::string::npos) return;
        const auto separator = row.find('\t', marker + catalog_id_marker.size());
        if (separator == std::string::npos) return;
        const auto end = row.find('\t', separator + 1);
        if (end != std::string::npos) row.erase(marker, end + 1 - marker);
    }
}

#endif
