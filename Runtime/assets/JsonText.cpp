#include "assets/JsonText.h"

#include <yyjson.h>

#include <algorithm>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>

namespace {

using Document = std::unique_ptr<yyjson_doc, void (*)(yyjson_doc*)>;

Document read(std::string_view text) { return {yyjson_read(text.data(), text.size(), YYJSON_READ_NOFLAG), yyjson_doc_free}; }

constexpr int kDeepest = 200;  // nlohmann reads what is deeper; here, each level needs some of the stack

std::string_view textOf(yyjson_val* v) { return {yyjson_get_str(v), yyjson_get_len(v)}; }

// False if it is too deep.
template <typename Json>
bool convert(yyjson_val* v, Json& out, int depth) {
    switch (yyjson_get_type(v)) {
        case YYJSON_TYPE_OBJ: {
            if (depth >= kDeepest) return false;
            out           = Json::object();
            auto&  object = out.template get_ref<typename Json::object_t&>();
            size_t i, count;
            yyjson_val *key, *value;
            if constexpr (std::is_same_v<Json, nlohmann::ordered_json>) {
                // A list, in which nlohmann looks for each name before it adds one. If a name is there twice, the last one counts.
                object.reserve(yyjson_obj_size(v));
                std::unordered_map<std::string_view, size_t> known;  // only for large ones
                const bool                                   large = yyjson_obj_size(v) > 24;
                yyjson_obj_foreach(v, i, count, key, value) {
                    const std::string_view name = textOf(key);
                    size_t                 at   = object.size();
                    if (large) at = known.try_emplace(name, at).first->second;
                    else at = static_cast<size_t>(std::find_if(object.begin(), object.end(), [&](const auto& o) { return o.first == name; }) - object.begin());
                    if (at == object.size()) static_cast<typename Json::object_t::Container&>(object).emplace_back(std::string(name), Json());
                    if (!convert(value, object.begin()[static_cast<std::ptrdiff_t>(at)].second, depth + 1)) return false;
                }
            } else {
                yyjson_obj_foreach(v, i, count, key, value) if (!convert(value, object[std::string(textOf(key))], depth + 1)) return false;
            }
            return true;
        }
        case YYJSON_TYPE_ARR: {
            if (depth >= kDeepest) return false;
            out           = Json::array();
            auto&  array  = out.template get_ref<typename Json::array_t&>();
            size_t i, count;
            yyjson_val* value;
            array.resize(yyjson_arr_size(v));
            yyjson_arr_foreach(v, i, count, value) if (!convert(value, array[i], depth + 1)) return false;
            return true;
        }
        case YYJSON_TYPE_STR: out = std::string(textOf(v)); return true;
        case YYJSON_TYPE_BOOL: out = yyjson_get_bool(v); return true;
        case YYJSON_TYPE_NUM:
            if (yyjson_is_uint(v)) out = yyjson_get_uint(v);
            else if (yyjson_is_sint(v)) out = yyjson_get_sint(v);
            else out = yyjson_get_real(v);
            return true;
        default: out = nullptr; return true;
    }
}

}  // namespace

template <typename Json>
Json jsontext::parse(std::string_view text) {
    if (const Document d = read(text)) {
        Json out;
        if (convert(yyjson_doc_get_root(d.get()), out, 0)) return out;
    }
    return Json::parse(text);  // knows best what to say
}
template nlohmann::json         jsontext::parse<nlohmann::json>(std::string_view);
template nlohmann::ordered_json jsontext::parse<nlohmann::ordered_json>(std::string_view);

bool jsontext::valid(std::string_view text) { return read(text) || nlohmann::json::accept(text); }
