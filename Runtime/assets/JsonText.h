#pragma once

#include <nlohmann/json.hpp>

#include <string_view>

// Reads JSON several times as fast as nlohmann::json::parse(), with the library yyjson, and gives the same. What is wrong is told by the same
// exceptions, too.
namespace jsontext {

template <typename Json>  // nlohmann::json or nlohmann::ordered_json
Json parse(std::string_view text);
bool valid(std::string_view text);

}  // namespace jsontext
