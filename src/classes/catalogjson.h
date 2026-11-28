#ifndef ALIENORUM_CATALOGJSON_H
#define ALIENORUM_CATALOGJSON_H

#include <ostream>
#include "nlohmann/json.hpp"

namespace alienorum
{
    inline nlohmann::json catalog_records(nlohmann::json document)
    {
        if (document.is_array() || document.is_discarded()) return document;
        if (document.is_object() && document.contains("type") && document.at("type") == "catalog"
            && document.contains("version") && document.at("version") == 1
            && document.contains("records") && document.at("records").is_array())
        {
            return std::move(document.at("records"));
        }
        return nlohmann::json(nlohmann::json::value_t::discarded);
    }

    inline void write_catalog_json(std::ostream& output, const nlohmann::json& rows, int indent = -1)
    {
        output << "{\"type\":\"catalog\",\"version\":1,\"records\":" << rows.dump(indent) << "}\n";
    }
}

#endif
