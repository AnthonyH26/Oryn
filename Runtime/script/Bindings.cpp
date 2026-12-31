// The module oryn, as described in oryn.pyi.
#include "script/ScriptHost.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "core/Noise.h"
#include "scene/Scene.h"
#include "terrain/TerrainEdit.h"

#include <nanobind/operators.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <set>

using SceneJson::json;

namespace scripting {
// What Python calls a Vec3. Wherever C++ takes or returns a glm::vec3, the conversion below does the rest.
struct Vec3 {
    glm::vec3 v{0.0f};
};
bool toVector(nanobind::handle from, glm::vec3& out) noexcept {
    if (nanobind::isinstance<Vec3>(from)) {
        out = nanobind::inst_ptr<Vec3>(from)->v;
        return true;
    }
    PyObject* const o = from.ptr();
    const bool      tuple = PyTuple_Check(o);
    if (!tuple && !PyList_Check(o)) return false;
    if ((tuple ? PyTuple_GET_SIZE(o) : PyList_GET_SIZE(o)) != 3) return false;
    for (int i = 0; i < 3; ++i) {
        const double d = PyFloat_AsDouble(tuple ? PyTuple_GET_ITEM(o, i) : PyList_GET_ITEM(o, i));
        if (d == -1.0 && PyErr_Occurred()) {
            PyErr_Clear();
            return false;
        }
        out[i] = static_cast<float>(d);
    }
    return true;
}
}  // namespace scripting

NAMESPACE_BEGIN(NB_NAMESPACE)
NAMESPACE_BEGIN(detail)
template <> struct type_caster<glm::vec3> {
    NB_TYPE_CASTER(glm::vec3, const_name("Vec3"))

    bool from_python(handle src, uint32_t, cleanup_list*) noexcept { return scripting::toVector(src, value); }
    static handle from_cpp(const glm::vec3& v, rv_policy, cleanup_list*) noexcept { return nanobind::cast(scripting::Vec3{v}).release(); }
};
NAMESPACE_END(detail)
NAMESPACE_END(NB_NAMESPACE)

namespace scripting {
namespace {

using namespace nb::literals;

glm::vec3 finite(const glm::vec3& v) {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) throw nb::value_error("the numbers must be finite");
    return v;
}
float finite(float v) {
    if (!std::isfinite(v)) throw nb::value_error("the number must be finite");
    return v;
}

ScriptHost& host() {
    if (!currentHost()) throw std::runtime_error("this only works while a game is running, not while the file is being read");
    return *currentHost();
}
oryn::Game& game() { return host().runtime().game(); }

std::string filePath(const std::string& file) { return files::normalized(files::toUtf8(currentFolder() / files::toPath(file))); }

// ---- Names: rigid_body in Python, rigidBody in scenes ----

std::string camel(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '_' && i + 1 < s.size() && i > 0) out += static_cast<char>(std::toupper(static_cast<unsigned char>(s[++i])));
        else out += s[i];
    }
    return out;
}
std::string snake(const std::string& s) {
    std::string out;
    for (const char c : s) {
        if (std::isupper(static_cast<unsigned char>(c))) out += '_';
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// What each component has, so that misspelt names are noticed. Must be the same as in oryn.pyi, which a test checks.
const std::vector<std::pair<const char*, std::vector<const char*>>> kProperties = {
    {"mesh", {"shape", "model", "block", "shadows"}},
    {"material", {"color", "gradient", "roughness", "metallic", "emissive", "imported", "color_map", "normal_map", "metallic_roughness_map", "occlusion_map", "emissive_map", "tiling", "mirror", "opacity", "refraction", "clarity", "waves",
                  "pattern", "pattern_color", "pattern_amount", "pattern_size", "pattern_sharpness", "pattern_roughness", "pattern_metallic", "pattern_height", "pattern_upward",
                  "scatter", "scatter_color", "scatter_depth", "file"}},
    {"light", {"type", "color", "intensity", "range", "angle", "softness", "shadows", "size"}},
    {"rigidBody", {"type", "mass", "friction", "bounciness", "layer", "shape", "shape_size", "shape_offset", "shape_axis", "lock_move", "lock_turn"}},
    {"joint", {"type", "target", "anchor", "axis", "limited", "min", "max", "motor", "speed", "goal", "force", "friction", "stiffness", "damping", "target_anchor",
               "length", "break_force", "collide"}},
    {"player", {"move_speed", "sprint_speed", "walk_speed", "crouch_speed", "acceleration", "air_control", "jump_height", "jump_buffer", "coyote_time",
                "crouch_height", "step_height", "max_slope", "push_force", "turn_speed"}},
    {"navigator", {"speed", "acceleration", "turn_speed", "stop_distance", "target", "avoid"}},
    {"camera", {"mode", "target", "offset", "distance", "avoid_walls", "focus", "sensitivity", "invert_x", "invert_y", "fov", "near", "far", "orthographic", "picture", "picture_width", "picture_height", "picture_rate", "automatic",
                "start_time", "duration", "blend"}},
    {"animation", {"clip", "speed", "loop", "preset", "clip_files", "root_motion", "parameters", "layers", "events", "ik", "morphs"}},
    {"attachment", {"bone"}},
    {"sound", {"file", "start", "event", "volume", "pitch", "loop", "group", "spatial", "full_distance", "range"}},
    {"listener", {}},
    {"ui", {"kind", "visible", "enabled", "order", "anchor", "offset", "size", "stretch", "layout", "gap", "padding", "color", "opacity", "radius", "text",
            "text_color", "font_size", "font", "scroll", "scrolled", "align", "image", "value", "min", "max", "step", "fill_color", "setting"}},
    {"particles", {"effect", "active", "rate", "burst", "duration", "warm", "lifetime", "variation", "area", "speed", "spread", "gravity", "drag", "turbulence", "hit", "bounce", "size",
                   "end_size", "stretch", "spin", "color", "end_color", "opacity", "fade_in", "brightness", "additive", "lit", "detail", "attached", "texture"}},
    {"terrain", {"tiles", "spacing", "layers", "plants"}},
    {"area", {"distance"}},
    {"decal", {"opacity", "angle", "distance", "order", "moving"}},
    {"scripts", {"files"}},
    {"network", {"movement", "animation", "owner", "stays"}}};

const std::vector<const char*>& propertiesOf(const std::string& component) {
    for (const auto& [name, list] : kProperties) if (name == component) return list;
    throw nb::attribute_error(("there is no component \"" + snake(component) + "\"").c_str());
}
void checkProperty(const std::string& component, const std::string& name) {
    const auto& known = propertiesOf(component);
    if (std::any_of(known.begin(), known.end(), [&](const char* k) { return name == k; })) return;
    std::string names;
    for (const char* k : known) names += (names.empty() ? "" : ", ") + std::string(k);
    throw nb::attribute_error((snake(component) + " has no \"" + name + "\", but: " + names).c_str());
}

// ---- Components ----

struct Component {
    PyEntity    entity;
    std::string key;
};

json read(const Component& c) {
    const Scene&       scene = host().runtime().scene();
    const entt::entity e     = c.entity.get().exists() ? scene.findById(c.entity.id) : entt::entity{entt::null};
    json               j     = e == entt::null ? json() : SceneJson::component(scene, e, c.key, currentFolder());
    if (j.is_null()) throw std::runtime_error("the entity no longer has a " + snake(c.key));
    return j;
}

// One of its values, if that can be had without all the others.
json quickly(const Component& c, const std::string& name, const std::string& property) {
    if (snake(property) != name) return nullptr;  // misspelt
    const Scene& scene = host().runtime().scene();
    return c.entity.get().exists() ? SceneJson::quickly(scene, scene.findById(c.entity.id), c.key, property) : json();
}

json componentJson(const std::string& key, nb::handle value) {
    if (value.is_none()) return nullptr;
    if (nb::isinstance<Component>(value)) {
        const Component& other = *nb::inst_ptr<Component>(value);
        if (other.key != key) throw nb::type_error(("this is not a " + snake(key)).c_str());
        return read(other);
    }
    if (!nb::isinstance<nb::dict>(value)) throw nb::type_error((snake(key) + " must be a dict, or None to remove it").c_str());
    json j = json::object();
    for (const auto& [k, v] : nb::borrow<nb::dict>(value)) {
        const std::string name = nb::cast<std::string>(k);
        checkProperty(key, name);
        j[camel(name)] = toJson(v);
    }
    return j;
}

void apply(const oryn::Entity& entity, const std::string& key, const json& value) {
    if (!entity.exists()) return;
    std::string warning;
    SceneJson::setComponent(entity, key, value, currentFolder(), warning);
    if (!warning.empty()) throw std::runtime_error(warning);
}

// ---- Events ----

oryn::Event::Type eventType(const std::string& name) {
    const std::string wanted = camel(name);
    std::string       names;
    for (int i = 0; i < static_cast<int>(oryn::Event::Type::Count); ++i) {
        const auto type = static_cast<oryn::Event::Type>(i);
        if (wanted == oryn::eventTypeName(type)) return type;
        names += (i ? ", " : "") + std::string(oryn::eventTypeName(type));
    }
    throw nb::value_error(("there is no event \"" + name + "\", but: " + names).c_str());
}

struct PyGame {};
struct PyInput {
    EntityId entity = 0;  // 0: of whoever plays here
    uint32_t game   = 0;
    const Input& get() const;
};
const Input& PyInput::get() const { return entity ? PyEntity{entity, game}.get().input() : host().runtime().game().input(); }
struct PySettings {};
struct PyEnvironment {};
void checkEnvironment(const std::string& name) {
    std::string names;
    for (const char* k : SceneJson::lookOf()) {
        if (snake(k) == name) return;
        names += (names.empty() ? "" : ", ") + snake(k);
    }
    if (name != "sky") throw nb::attribute_error(("the environment has no \"" + name + "\", but: sky, " + names).c_str());
}
struct PyNetwork {};

ScriptValue settingValue(nb::handle v) {
    if (nb::isinstance<nb::bool_>(v)) return nb::cast<bool>(v);
    if (nb::isinstance<nb::int_>(v) || nb::isinstance<nb::float_>(v)) {
        const double d = nb::cast<double>(v);
        if (!std::isfinite(d)) throw nb::value_error("the number must be finite");
        return d;
    }
    if (nb::isinstance<nb::str>(v)) return nb::cast<std::string>(v);
    throw nb::type_error("a setting is a bool, a number or a text");
}
const GameSetting& settingNamed(const std::string& name) {
    const GameSetting* s = game().settings().find(name);
    if (s && s->kind != GameSetting::Kind::Keys) return *s;
    throw nb::key_error(("there is no setting \"" + name + "\"").c_str());
}

struct PyEvent {
    std::string           type, name, otherName, text;
    float                 time = 0.0f, speed = 0.0f;
    uint32_t              player = 0;
    nb::object            data;
    std::optional<PyEntity> entity, other;
    glm::vec3             point{0.0f}, normal{0.0f};
};
struct PyHit {
    std::optional<PyEntity> entity;
    glm::vec3               point{0.0f}, normal{0.0f};
    float                   distance = 0.0f;
};

std::optional<PyEntity> optional(const oryn::Entity& e) {
    return e.exists() ? std::optional<PyEntity>(PyEntity{e.id(), host().serial()}) : std::nullopt;
}

glm::vec3 degrees(const glm::quat& q) { return WorldTransform{glm::vec3(0.0f), q, glm::vec3(1.0f)}.asTransform().rotation; }
glm::quat orientation(const glm::vec3& rotation) {
    Transform t;
    t.rotation = finite(rotation);
    return t.orientation();
}

std::vector<PyEntity> many(const std::vector<oryn::Entity>& all) {
    std::vector<PyEntity> list;
    for (const oryn::Entity& e : all) list.push_back({e.id(), host().serial()});
    return list;
}
std::optional<PyHit> hitOf(const std::optional<oryn::Hit>& hit) {
    if (!hit) return std::nullopt;
    return PyHit{optional(hit->entity), hit->point, hit->normal, hit->distance};
}
Probe probe(float radius, const std::optional<glm::vec3>& box, const glm::vec3& rotation) {
    if (!box && !(finite(radius) > 0.0f)) throw nb::value_error("the radius must be more than 0");
    if (box && !(finite(*box).x > 0.0f && box->y > 0.0f && box->z > 0.0f)) throw nb::value_error("the box must be larger than 0 along each side");
    return {radius, box.value_or(glm::vec3(0.0f)), orientation(rotation)};
}
Tags tagsOf(nb::handle value) {
    Tags tags;
    if (value.is_none()) return tags;
    if (nb::isinstance<nb::str>(value)) throw nb::type_error("tags are a list, such as [\"enemy\"]");
    for (const nb::handle x : value) {
        if (!nb::isinstance<nb::str>(x)) throw nb::type_error("a tag is a text");
        tags.add(nb::cast<std::string>(x));
    }
    return tags;
}

glm::vec3 safeNormal(const glm::vec3& v) {
    const float length = glm::length(v);
    return length > 1e-12f ? v / length : glm::vec3(0.0f);
}

nb::object spawn(std::optional<std::string> shape, const glm::vec3& position, const glm::vec3& rotation, nb::handle scale, const std::string& name,
                 std::optional<PyEntity> parent, const nb::kwargs& components) {
    EntityData d;
    d.name = name;
    if (parent) d.parent = parent->id;
    d.transform.position = finite(position);
    d.transform.rotation = finite(rotation);
    glm::vec3 size(1.0f);
    if (!toVector(scale, size)) size = glm::vec3(nb::cast<float>(scale));
    d.transform.scale = finite(size);
    json j            = json::object();
    if (shape) {
        j["mesh"]     = {{"shape", *shape}};
        j["material"] = json::object();
        d.get<RigidBody>().emplace();
        if (name.empty()) d.name = *shape;
    }
    for (const auto& [k, v] : components) {
        const std::string key = camel(nb::cast<std::string>(k));
        if (key == "tags") {
            if (Tags tags = tagsOf(v); !tags.names.empty()) d.get<Tags>() = std::move(tags);
            continue;
        }
        propertiesOf(key);
        j[key] = componentJson(key, v);
    }
    std::string warning;
    SceneJson::read(j, d, currentFolder(), warning);
    if (!warning.empty()) throw std::runtime_error(warning);
    return wrap(game().spawn(std::move(d)));
}

}  // namespace

// ---- Conversions ----

oryn::Entity PyEntity::get() const {
    ScriptHost* h = currentHost();
    return h && h->serial() == game ? h->runtime().game().entity(id) : oryn::Entity();
}

nb::object wrap(const oryn::Entity& e) { return e.exists() ? nb::cast(PyEntity{e.id(), host().serial()}) : nb::none(); }

nb::object toPython(const ScriptValue& value, bool integer) {
    if (const ScriptList* list = std::get_if<ScriptList>(&value)) {
        nb::list out;
        for (const ScriptItem& item : list->items) out.append(toPython(toValue(item), integer));
        return out;
    }
    if (const bool* b = std::get_if<bool>(&value)) return nb::bool_(*b);
    if (const double* d = std::get_if<double>(&value)) return integer ? nb::object(nb::int_(static_cast<int64_t>(std::llround(*d)))) : nb::object(nb::float_(*d));
    if (const std::string* s = std::get_if<std::string>(&value)) return nb::str(s->c_str(), s->size());
    if (const glm::vec3* v = std::get_if<glm::vec3>(&value)) return nb::cast(*v);
    return wrap(game().entity(std::get<EntityRef>(value).id));
}

nb::object toPython(const json& j) {
    switch (j.type()) {
        case json::value_t::null: return nb::none();
        case json::value_t::boolean: return nb::bool_(j.get<bool>());
        case json::value_t::number_integer:
        case json::value_t::number_unsigned: return nb::int_(j.get<int64_t>());
        case json::value_t::number_float: return nb::float_(j.get<double>());
        case json::value_t::string: return nb::cast(j.get<std::string>());
        case json::value_t::array: {
            if (j.size() == 3 && std::all_of(j.begin(), j.end(), [](const json& x) { return x.is_number() && std::abs(x.get<double>()) < 1e30; })) return nb::cast(glm::vec3(j[0], j[1], j[2]));
            nb::list list;
            for (const json& x : j) list.append(toPython(x));
            return list;
        }
        default: {
            nb::dict dict;
            for (const auto& [key, x] : j.items()) dict[nb::cast(key)] = toPython(x);
            return dict;
        }
    }
}

// Like messages, but entities stay entities, tuples stay tuples, and lists of three numbers stay lists.
json toShared(nb::handle value) {
    if (nb::isinstance<PyEntity>(value)) return {{"$entity", nb::inst_ptr<PyEntity>(value)->id}};
    if (nb::isinstance<Vec3>(value)) return {{"$vec", toJson(value)}};
    if (nb::isinstance<nb::dict>(value)) {
        json j = json::array();
        for (const auto& [k, v] : nb::borrow<nb::dict>(value)) j.push_back(json::array({toShared(k), toShared(v)}));
        return {{"$dict", std::move(j)}};
    }
    const bool tuple = nb::isinstance<nb::tuple>(value);
    if (!tuple && !nb::isinstance<nb::list>(value)) return toJson(value);
    json j = json::array();
    for (const nb::handle x : value) j.push_back(toShared(x));
    return tuple ? json{{"$tuple", std::move(j)}} : j;
}

nb::object fromShared(const json& j) {
    if (j.is_array()) {
        nb::list list;
        for (const json& x : j) list.append(fromShared(x));
        return list;
    }
    if (!j.is_object()) return toPython(j);
    if (const auto it = j.find("$entity"); it != j.end() && it->is_number_unsigned()) return wrap(game().entity(it->get<EntityId>()));
    if (const auto it = j.find("$vec"); it != j.end()) return toPython(*it);
    if (const auto it = j.find("$tuple"); it != j.end()) return nb::tuple(fromShared(*it));
    nb::dict dict;
    if (const auto it = j.find("$dict"); it != j.end() && it->is_array()) {
        for (const json& pair : *it) if (pair.is_array() && pair.size() == 2 && !pair[0].is_structured()) dict[fromShared(pair[0])] = fromShared(pair[1]);
    }
    return dict;
}

json toJson(nb::handle value) {
    if (value.is_none()) return nullptr;
    if (nb::isinstance<nb::bool_>(value)) return nb::cast<bool>(value);
    if (nb::isinstance<nb::int_>(value)) return nb::cast<int64_t>(value);
    if (nb::isinstance<nb::float_>(value)) {
        const double d = nb::cast<double>(value);
        if (!std::isfinite(d)) throw nb::value_error("the number must be finite");
        return d;
    }
    if (nb::isinstance<nb::str>(value)) return nb::cast<std::string>(value);
    if (nb::isinstance<Vec3>(value)) return SceneJson::toJson(finite(nb::inst_ptr<Vec3>(value)->v));
    if (nb::isinstance<PyEntity>(value)) return nb::inst_ptr<PyEntity>(value)->id;
    if (nb::isinstance<nb::dict>(value)) {
        json j = json::object();
        for (const auto& [k, v] : nb::borrow<nb::dict>(value)) j[nb::cast<std::string>(k)] = toJson(v);
        return j;
    }
    if (nb::isinstance<nb::list>(value) || nb::isinstance<nb::tuple>(value)) {
        json j = json::array();
        for (const nb::handle x : value) j.push_back(toJson(x));
        return j;
    }
    throw nb::type_error("a value of this type cannot be used here");
}

nb::object toPython(const oryn::Event& e, EntityId self) {
    PyEvent out;
    const bool other = self && self == e.other && self != e.entity;
    out.type         = oryn::eventTypeName(e.type);
    out.time         = e.time;
    out.speed        = e.speed;
    out.text         = e.text;
    out.player       = e.player;
    out.data         = e.type == oryn::Event::Type::Message ? toPython(jsontext::parse<json>(e.text)) : nb::none();
    out.point        = e.point;
    out.normal       = other ? -e.normal : e.normal;
    out.name         = other ? e.otherName : e.name;
    out.otherName    = other ? e.name : e.otherName;
    out.entity       = optional(game().entity(other ? e.other : e.entity));
    out.other        = optional(game().entity(other ? e.entity : e.other));
    return nb::cast(std::move(out));
}

}  // namespace scripting

using namespace scripting;

NB_MODULE(oryn, m) {
    using namespace nb::literals;
    m.def("_print", [](const std::string& text) { print(text); });

    nb::class_<Vec3>(m, "Vec3")
        .def("__init__", [](Vec3* v, float x, float y, float z) { new (v) Vec3{{x, y, z}}; }, "x"_a = 0.0f, "y"_a = 0.0f, "z"_a = 0.0f)
        .def_prop_ro("x", [](const Vec3& a) { return a.v.x; })
        .def_prop_ro("y", [](const Vec3& a) { return a.v.y; })
        .def_prop_ro("z", [](const Vec3& a) { return a.v.z; })
        .def_prop_ro("length", [](const Vec3& a) { return glm::length(a.v); })
        .def_prop_ro("normalized", [](const Vec3& a) { return safeNormal(a.v); })
        .def("replace", [](const Vec3& a, std::optional<float> x, std::optional<float> y, std::optional<float> z) {
                return glm::vec3(x.value_or(a.v.x), y.value_or(a.v.y), z.value_or(a.v.z)); },
            nb::kw_only(), "x"_a = nb::none(), "y"_a = nb::none(), "z"_a = nb::none())
        .def("dot", [](const Vec3& a, const glm::vec3& b) { return glm::dot(a.v, b); }, "other"_a)
        .def("cross", [](const Vec3& a, const glm::vec3& b) { return glm::cross(a.v, b); }, "other"_a)
        .def("distance", [](const Vec3& a, const glm::vec3& b) { return glm::distance(a.v, b); }, "other"_a)
        .def("lerp", [](const Vec3& a, const glm::vec3& b, float t) { return a.v + (b - a.v) * t; }, "other"_a, "t"_a)
        .def("towards", [](const Vec3& a, const glm::vec3& b, float by) {
                const float d = glm::distance(a.v, b);
                return d <= by || d < 1e-12f ? b : a.v + (b - a.v) * (by / d); }, "target"_a, "distance"_a)
        .def("__add__", [](const Vec3& a, const glm::vec3& b) { return a.v + b; }, nb::is_operator())
        .def("__radd__", [](const Vec3& a, const glm::vec3& b) { return b + a.v; }, nb::is_operator())
        .def("__sub__", [](const Vec3& a, const glm::vec3& b) { return a.v - b; }, nb::is_operator())
        .def("__rsub__", [](const Vec3& a, const glm::vec3& b) { return b - a.v; }, nb::is_operator())
        .def("__mul__", [](const Vec3& a, float b) { return a.v * b; }, nb::is_operator())
        .def("__mul__", [](const Vec3& a, const glm::vec3& b) { return a.v * b; }, nb::is_operator())
        .def("__rmul__", [](const Vec3& a, float b) { return a.v * b; }, nb::is_operator())
        .def("__truediv__", [](const Vec3& a, float b) {
                if (b == 0.0f) {
                    PyErr_SetString(PyExc_ZeroDivisionError, "division by zero");
                    nb::raise_python_error();
                }
                return a.v / b; }, nb::is_operator())
        .def("__neg__", [](const Vec3& a) { return -a.v; })
        .def("__getitem__", [](const Vec3& a, int i) {
                if (i < 0) i += 3;
                if (i < 0 || i > 2) throw nb::index_error();
                return a.v[i]; })
        .def("__iter__", [](const Vec3& a) { return nb::iter(nb::make_tuple(a.v.x, a.v.y, a.v.z)); })
        .def("__len__", [](const Vec3&) { return 3; })
        .def("__eq__", [](const Vec3& a, const glm::vec3& b) { return a.v == b; }, nb::is_operator())
        .def("__hash__", [](const Vec3& a) { return nb::hash(nb::make_tuple(a.v.x, a.v.y, a.v.z)); })
        .def("__repr__", [](const Vec3& a) {
                char text[96];
                std::snprintf(text, sizeof(text), "Vec3(%g, %g, %g)", static_cast<double>(a.v.x), static_cast<double>(a.v.y), static_cast<double>(a.v.z));
                return std::string(text); });

    nb::class_<Component> component(m, "Component");
    component
        .def("__getattr__", [](const Component& c, const std::string& name) -> nb::object {
                const std::string property = camel(name);
                if (const json j = quickly(c, name, property); !j.is_null()) return toPython(j);
                checkProperty(c.key, name);
                const json j  = read(c);
                const auto it = j.find(property);
                return it == j.end() ? nb::none() : toPython(*it); })
        .def("__setattr__", [](const Component& c, const std::string& name, nb::handle value) {
                checkProperty(c.key, name);
                apply(c.entity.get(), c.key, {{camel(name), toJson(value)}}); }, "name"_a, "value"_a.none())
        .def("set", [](const Component& c, const nb::kwargs& values) { apply(c.entity.get(), c.key, componentJson(c.key, values)); })
        .def("to_dict", [](const Component& c) {
                nb::dict out;
                const json j = read(c);  // has to outlive the loop
                for (const auto& [key, value] : j.items()) out[nb::cast(snake(key))] = toPython(value);
                return out; })
        .def("__repr__", [](const Component& c) { return "<" + snake(c.key) + " " + read(c).dump() + ">"; });

    nb::class_<PyEntity> entity(m, "Entity");
    entity.def_prop_ro("id", [](const PyEntity& e) { return e.id; })
        .def_prop_ro("exists", [](const PyEntity& e) { return e.get().exists(); })
        .def("__bool__", [](const PyEntity& e) { return e.get().exists(); })
        .def("__eq__", [](const PyEntity& a, const PyEntity& b) { return a == b; }, nb::is_operator())
        .def("__hash__", [](const PyEntity& e) { return e.id; })
        .def("__repr__", [](const PyEntity& e) { return e.get().exists() ? "<Entity " + std::to_string(e.id) + " \"" + e.get().name() + "\">" : "<Entity that is gone>"; })
        .def_prop_rw("name", [](const PyEntity& e) { return e.get().name(); }, [](const PyEntity& e, const std::string& v) { e.get().setName(v); })
        .def_prop_rw("tags", [](const PyEntity& e) {
                const auto tags = e.get().get<Tags>();
                return nb::tuple(nb::cast(tags ? tags->names : std::vector<std::string>{})); },
            [](const PyEntity& e, nb::handle value) {
                const Tags tags = tagsOf(value);
                if (tags.names.empty()) e.get().remove<Tags>();
                else e.get().set(tags); }, nb::for_setter(nb::arg("value").none()))
        .def("has_tag", [](const PyEntity& e, const std::string& tag) { return e.get().hasTag(tag); }, "tag"_a)
        .def("add_tag", [](const PyEntity& e, const std::string& tag) { e.get().setTag(tag); }, "tag"_a)
        .def("remove_tag", [](const PyEntity& e, const std::string& tag) { e.get().setTag(tag, false); }, "tag"_a)
        .def_prop_rw("position", [](const PyEntity& e) { return e.get().position(); }, [](const PyEntity& e, const glm::vec3& v) { e.get().setPosition(finite(v)); })
        .def_prop_rw("rotation", [](const PyEntity& e) { return degrees(e.get().rotation()); }, [](const PyEntity& e, const glm::vec3& v) { e.get().setRotation(orientation(v)); })
        .def_prop_rw("scale", [](const PyEntity& e) { return e.get().scale(); }, [](const PyEntity& e, const glm::vec3& v) { e.get().setScale(finite(v)); })
        .def_prop_rw("local_position", [](const PyEntity& e) { return e.get().localTransform().position; },
            [](const PyEntity& e, const glm::vec3& v) { Transform t = e.get().localTransform(); t.position = finite(v); e.get().setLocalTransform(t); })
        .def_prop_rw("local_rotation", [](const PyEntity& e) { return e.get().localTransform().rotation; },
            [](const PyEntity& e, const glm::vec3& v) { Transform t = e.get().localTransform(); t.rotation = finite(v); e.get().setLocalTransform(t); })
        .def_prop_rw("local_scale", [](const PyEntity& e) { return e.get().localTransform().scale; },
            [](const PyEntity& e, const glm::vec3& v) { Transform t = e.get().localTransform(); t.scale = finite(v); e.get().setLocalTransform(t); })
        .def_prop_ro("forward", [](const PyEntity& e) { return e.get().forward(); })
        .def_prop_ro("right", [](const PyEntity& e) { return e.get().rotation() * glm::vec3(1, 0, 0); })
        .def_prop_ro("up", [](const PyEntity& e) { return e.get().rotation() * glm::vec3(0, 1, 0); })
        .def("rotate", [](const PyEntity& e, const glm::vec3& axis, float by) {
                const glm::vec3 a = safeNormal(finite(axis));
                if (a != glm::vec3(0.0f)) e.get().setRotation(glm::angleAxis(glm::radians(finite(by)), a) * e.get().rotation()); }, "axis"_a, "degrees"_a)
        .def("look_at", [](const PyEntity& e, const glm::vec3& point, bool model) {
                glm::vec3 to = safeNormal(finite(point) - e.get().position());
                if (to == glm::vec3(0.0f)) return;
                if (model) to = -to;
                e.get().setRotation(glm::quatLookAt(to, std::abs(to.y) > 0.9999f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0))); }, "point"_a, "model"_a = false)
        .def_prop_rw("parent", [](const PyEntity& e) { return optional(e.get().parent()); },
            [](const PyEntity& e, std::optional<PyEntity> p) {
                if (!e.get().setParent(p ? p->get() : oryn::Entity()) && e.get().exists()) throw nb::value_error("the parent is gone, or beneath the entity itself"); },
            nb::for_setter(nb::arg("value").none()))
        .def_prop_ro("children", [](const PyEntity& e) {
                std::vector<PyEntity> list;
                for (const oryn::Entity& c : e.get().children()) list.push_back({c.id(), e.game});
                return list; })
        .def_prop_rw("velocity", [](const PyEntity& e) { return e.get().velocity(); }, [](const PyEntity& e, const glm::vec3& v) { e.get().setVelocity(finite(v)); })
        .def_prop_rw("angular_velocity", [](const PyEntity& e) { return e.get().angularVelocity(); }, [](const PyEntity& e, const glm::vec3& v) { e.get().setAngularVelocity(finite(v)); })
        .def_prop_ro("grounded", [](const PyEntity& e) { return e.get().grounded(); })
        .def_prop_ro("crouching", [](const PyEntity& e) { return e.get().crouching(); })
        .def("apply_force", [](const PyEntity& e, const glm::vec3& f) { e.get().applyForce(finite(f)); }, "newtons"_a)
        .def("apply_impulse", [](const PyEntity& e, const glm::vec3& f, std::optional<glm::vec3> point) {
                if (point) e.get().applyImpulse(finite(f), finite(*point));
                else e.get().applyImpulse(finite(f)); }, "newton_seconds"_a, "point"_a = nb::none())
        .def_prop_ro("joint_position", [](const PyEntity& e) { return e.get().jointPosition(); })
        .def("go_to", [](const PyEntity& e, const glm::vec3& goal) {
                if (e.get().exists() && !e.get().get<Navigator>()) throw std::runtime_error("the entity has no navigator component");
                return e.get().goTo(finite(goal)); }, "goal"_a)
        .def("burst", [](const PyEntity& e, int count, std::optional<bool> everybody) {
                if (e.get().exists() && !e.get().get<ParticleEmitter>()) throw std::runtime_error("the entity has no particles component");
                e.get().burst(count, everybody.value_or(host().forEverybody())); }, "count"_a, "everybody"_a = nb::none())
        .def("ground_height", [](const PyEntity& e, const glm::vec3& point) -> std::optional<float> {
                const auto land = e.get().get<Terrain>();
                return land ? land->heightAt(host().runtime().scene().world(host().runtime().scene().findById(e.id)), finite(point)) : std::nullopt; }, "point"_a)
        .def("ground_layer", [](const PyEntity& e, const glm::vec3& point) {
                const auto land  = e.get().get<Terrain>();
                const int  layer = land ? land->layerAt(host().runtime().scene().world(host().runtime().scene().findById(e.id)), finite(point)) : -1;
                return layer < 0 ? std::string() : land->layers[static_cast<size_t>(layer)].name; }, "point"_a)
        .def("shape_ground", [](const PyEntity& e, const std::string& op, std::optional<bool> everybody, const nb::kwargs& values) {
                json change = {{"op", camel(op)}};
                for (const auto& [k, v] : values) change[camel(nb::cast<std::string>(k))] = toJson(v);
                e.get().shapeGround(change.dump(), files::toUtf8(currentFolder()), everybody.value_or(host().forEverybody())); }, "op"_a, nb::kw_only(), "everybody"_a = nb::none(), "values"_a)
        .def_prop_ro("owner", [](const PyEntity& e) { return e.get().owner(); })
        .def_prop_ro("mine", [](const PyEntity& e) { return e.get().mine(); })
        .def_prop_ro("area_loaded", [](const PyEntity& e) { return e.get().areaLoaded(); })
        .def_prop_ro("input", [](const PyEntity& e) { return PyInput{e.id, e.game}; })
        .def("stop", [](const PyEntity& e) { e.get().stop(); })
        .def_prop_ro("navigating", [](const PyEntity& e) { return e.get().navigating(); })
        .def("play", [](const PyEntity& e, const std::string& state, float fade, int layer) { return e.get().play(state, fade, layer); }, "state"_a, "fade"_a = 0.2f, "layer"_a = 0)
        .def("playing", [](const PyEntity& e, int layer) { return e.get().animation(layer); }, "layer"_a = 0)
        .def("set_parameter", [](const PyEntity& e, const std::string& name, float v) { return e.get().setParameter(name, finite(v)); }, "name"_a, "value"_a)
        .def("parameter", [](const PyEntity& e, const std::string& name) { return e.get().parameter(name); }, "name"_a)
        .def("bone_position", [](const PyEntity& e, const std::string& bone) { return e.get().bonePosition(bone); }, "bone"_a)
        .def("play_sound", [](const PyEntity& e, std::optional<bool> everybody) { return e.get().playSound(everybody.value_or(host().forEverybody())); }, "everybody"_a = nb::none())
        .def("stop_sound", [](const PyEntity& e, float fade, std::optional<bool> everybody) { e.get().stopSound(fade, everybody.value_or(host().forEverybody())); }, "fade"_a = 0.05f, "everybody"_a = nb::none())
        .def_prop_ro("sound_playing", [](const PyEntity& e) { return e.get().soundPlaying(); })
        .def("get_script", [](const PyEntity& e, const std::string& name) { return e.get().exists() ? host().find(e.id, name) : nb::none(); }, "name"_a = "")
        .def("destroy", [](const PyEntity& e) { e.get().destroy(); });
    static std::vector<std::string> keys;  // the setters and getters keep references
    keys.reserve(kProperties.size());
    for (const auto& [key, unused] : kProperties) {
        const std::string& k = keys.emplace_back(key);
        entity.def_prop_rw(
            snake(k).c_str(),
            [&k](const PyEntity& e) -> nb::object {
                if (!e.get().exists() || !SceneJson::has(host().runtime().scene(), host().runtime().scene().findById(e.id), k)) return nb::none();
                return nb::cast(Component{e, k});
            },
            [&k](const PyEntity& e, nb::handle value) { apply(e.get(), k, componentJson(k, value)); }, nb::for_setter(nb::arg("value").none()));
    }

    nb::class_<PyEvent>(m, "Event")
        .def_ro("type", &PyEvent::type).def_ro("time", &PyEvent::time).def_ro("entity", &PyEvent::entity).def_ro("other", &PyEvent::other)
        .def_ro("name", &PyEvent::name).def_ro("other_name", &PyEvent::otherName).def_prop_ro("point", [](const PyEvent& e) { return e.point; })
        .def_prop_ro("normal", [](const PyEvent& e) { return e.normal; }).def_ro("speed", &PyEvent::speed).def_ro("text", &PyEvent::text)
        .def_ro("player", &PyEvent::player).def_prop_ro("data", [](const PyEvent& e) { return e.data; });
    nb::class_<PyHit>(m, "Hit")
        .def_ro("entity", &PyHit::entity).def_prop_ro("point", [](const PyHit& h) { return h.point; }).def_prop_ro("normal", [](const PyHit& h) { return h.normal; })
        .def_ro("distance", &PyHit::distance);

    nb::class_<oryn::SavedGame>(m, "SavedGame")
        .def_ro("name", &oryn::SavedGame::name).def_ro("scene", &oryn::SavedGame::scene).def_ro("date", &oryn::SavedGame::date).def_ro("time", &oryn::SavedGame::time);

    // For Helpers.py.
    m.def("_keep", [](nb::handle task) { host().keepTask(task); });
    m.def("_between", [](const glm::vec3& a, const glm::vec3& b, float t) { return degrees(glm::slerp(orientation(a), orientation(b), t)); });
    m.def("_entity", [](EntityId id) { return PyEntity{id, host().serial()}; });
    m.def("_component", [](EntityId id, const std::string& key) {
        propertiesOf(key);
        return Component{{id, host().serial()}, key}; });
    m.def("_route", [](nb::handle self, const std::string& function, const std::string& where, bool anybody, nb::handle arguments) { return host().route(self, function, where, anybody, arguments); });
    m.def("_graph", [](const std::string& path) {
        GraphSource s = ofGraph(path);
        return nb::make_tuple(s.text, s.places, s.problem); });
    m.def("_graph_watched", [](const std::string& path) {
        GraphSource s = ofGraph(path, true);
        return nb::make_tuple(s.text, s.lines); });
    m.def("_component_of", [](const Component& c) { return std::pair(c.entity.id, c.key); });

    nb::class_<PyGame>(m, "Game")
        .def_prop_ro("time", [](const PyGame&) { return game().time(); })
        .def_prop_ro("delta_time", [](const PyGame&) { return game().deltaTime(); })
        .def_prop_rw("time_scale", [](const PyGame&) { return game().timeScale(); }, [](const PyGame&, float s) { game().setTimeScale(finite(s)); })
        .def("click", [](const PyGame&, const PyEntity& e) { return game().click(e.get()); }, "element"_a)
        .def_prop_ro("entities", [](const PyGame&) {
                std::vector<PyEntity> list;
                for (const oryn::Entity& e : game().entities()) list.push_back({e.id(), host().serial()});
                return list; })
        .def("find", [](const PyGame&, const std::string& name) { return optional(game().find(name)); }, "name"_a)
        .def("noise", [](const PyGame&, float x, float y, int seed, int octaves) { return noise::layered({x, y}, static_cast<uint32_t>(seed), std::clamp(octaves, 1, 12), 0.5f); }, "x"_a, "y"_a = 0.0f, "seed"_a = 0, "octaves"_a = 1)
        .def("entity", [](const PyGame&, EntityId id) { return optional(game().entity(id)); }, "id"_a)
        .def("spawn", [](const PyGame&, std::optional<std::string> shape, const glm::vec3& position, const glm::vec3& rotation, nb::handle scale, const std::string& name,
                         std::optional<PyEntity> parent, const nb::kwargs& components) { return spawn(std::move(shape), position, rotation, scale, name, parent, components); },
            "shape"_a = nb::none(), "position"_a = nb::make_tuple(0, 0, 0), nb::kw_only(), "rotation"_a = nb::make_tuple(0, 0, 0), "scale"_a = 1.0f, "name"_a = "",
            "parent"_a = nb::none(), "components"_a)
        .def("place", [](const PyGame&, const std::string& prefab, const glm::vec3& position, std::optional<glm::vec3> rotation) {
                oryn::Entity e = game().place(filePath(prefab), position);
                if (!e.exists()) throw std::runtime_error("the prefab cannot be placed: " + prefab);
                if (rotation) e.setRotation(orientation(*rotation));
                return *optional(e); }, "prefab"_a, "position"_a = nb::make_tuple(0, 0, 0), "rotation"_a = nb::none())
        .def("clone", [](const PyGame&, const PyEntity& e) { return optional(game().clone(e.get())); }, "entity"_a)
        .def("after", [](const PyGame&, float seconds, nb::handle f) { return host().after(finite(seconds), f); }, "seconds"_a, "function"_a)
        .def("every", [](const PyGame&, float seconds, nb::handle f) { return host().every(finite(seconds), f); }, "seconds"_a, "function"_a)
        .def("cancel", [](const PyGame&, oryn::TimerId timer) { game().cancel(timer); }, "timer"_a)
        .def("on", [](const PyGame&, const std::string& type, nb::handle f, std::optional<PyEntity> only) {
                if (only && !only->get().exists()) return oryn::ListenerId(0);
                return host().on(eventType(type), only ? only->id : 0, f); }, "type"_a, "function"_a, "entity"_a = nb::none())
        .def("off", [](const PyGame&, oryn::ListenerId listener) { game().off(listener); }, "listener"_a)
        .def("raycast", [](const PyGame&, const glm::vec3& origin, const glm::vec3& direction, float distance, std::optional<PyEntity> ignored,
                           std::optional<std::vector<std::string>> layers) -> std::optional<PyHit> {
                return hitOf(game().raycast(finite(origin), finite(direction), finite(distance), ignored ? ignored->get() : oryn::Entity(), layers.value_or(std::vector<std::string>{}))); },
            "origin"_a, "direction"_a, "distance"_a = 1000.0f, "ignored"_a = nb::none(), "layers"_a = nb::none())
        .def("sweep", [](const PyGame&, const glm::vec3& origin, const glm::vec3& direction, float distance, float radius, std::optional<glm::vec3> box, const glm::vec3& rotation,
                         std::optional<PyEntity> ignored, std::optional<std::vector<std::string>> layers) {
                return hitOf(game().sweep(probe(radius, box, rotation), finite(origin), finite(direction), finite(distance), ignored ? ignored->get() : oryn::Entity(), layers.value_or(std::vector<std::string>{}))); },
            "origin"_a, "direction"_a, "distance"_a = 1000.0f, "radius"_a = 0.5f, "box"_a = nb::none(), "rotation"_a = nb::make_tuple(0, 0, 0), "ignored"_a = nb::none(), "layers"_a = nb::none())
        .def("overlap", [](const PyGame&, const glm::vec3& at, float radius, std::optional<glm::vec3> box, const glm::vec3& rotation, std::optional<PyEntity> ignored, std::optional<std::vector<std::string>> layers) {
                return many(game().overlap(probe(radius, box, rotation), finite(at), ignored ? ignored->get() : oryn::Entity(), layers.value_or(std::vector<std::string>{}))); },
            "at"_a, "radius"_a = 0.5f, "box"_a = nb::none(), "rotation"_a = nb::make_tuple(0, 0, 0), "ignored"_a = nb::none(), "layers"_a = nb::none())
        .def("tagged", [](const PyGame&, const std::string& tag, std::optional<glm::vec3> near_, std::optional<float> radius) {
                if (radius && !near_) throw nb::value_error("radius needs near, the place around which to look");
                return many(near_ ? game().tagged(tag, finite(*near_), radius.value_or(FLT_MAX)) : game().tagged(tag)); }, "tag"_a, "near"_a = nb::none(), "radius"_a = nb::none())
        .def("draw_line", [](const PyGame&, const glm::vec3& a, const glm::vec3& b, const glm::vec3& color, float seconds) { game().drawLine(finite(a), finite(b), finite(color), finite(seconds)); },
            "start"_a, "end"_a, "color"_a = nb::make_tuple(1.0f, 0.9f, 0.1f), "seconds"_a = 0.0f)
        .def("draw_sphere", [](const PyGame&, const glm::vec3& at, float radius, const glm::vec3& color, float seconds) { game().drawProbe(probe(radius, std::nullopt, glm::vec3(0.0f)), finite(at), finite(color), finite(seconds)); },
            "center"_a, "radius"_a = 0.5f, "color"_a = nb::make_tuple(1.0f, 0.9f, 0.1f), "seconds"_a = 0.0f)
        .def("draw_box", [](const PyGame&, const glm::vec3& at, const glm::vec3& size, const glm::vec3& rotation, const glm::vec3& color, float seconds) { game().drawProbe(probe(1.0f, size, rotation), finite(at), finite(color), finite(seconds)); },
            "center"_a, "size"_a = nb::make_tuple(1, 1, 1), "rotation"_a = nb::make_tuple(0, 0, 0), "color"_a = nb::make_tuple(1.0f, 0.9f, 0.1f), "seconds"_a = 0.0f)
        .def("draw_text", [](const PyGame&, const glm::vec3& at, nb::handle text, const glm::vec3& color, float seconds) { game().drawText(finite(at), nb::cast<std::string>(nb::str(text)), finite(color), finite(seconds)); },
            "at"_a, "text"_a.none(), "color"_a = nb::make_tuple(1, 1, 1), "seconds"_a = 0.0f)
        .def("translate", [](const PyGame&, nb::handle text) { return game().translate(nb::cast<std::string>(nb::str(text))); }, "text"_a)
        .def_prop_ro("language", [](const PyGame&) { return game().language(); })
        .def("find_path", [](const PyGame&, const glm::vec3& from, const glm::vec3& to) { return game().findPath(finite(from), finite(to)); }, "start"_a, "end"_a)
        .def("nearest_walkable", [](const PyGame&, const glm::vec3& point) { return game().nearestWalkable(finite(point)); }, "point"_a)
        .def("random_walkable", [](const PyGame&, const glm::vec3& around, float radius) { return game().randomWalkable(finite(around), finite(radius)); }, "around"_a, "radius"_a)
        .def("play_sound", [](const PyGame&, const std::string& file, float volume, float pitch, bool loop, const std::string& group, std::optional<glm::vec3> position,
                              float full, float range, std::optional<bool> everybody) {
                return game().playSound(filePath(file), {volume, pitch, loop, group, position, full, range, everybody.value_or(host().forEverybody())}); },
            "file"_a, "volume"_a = 1.0f, "pitch"_a = 1.0f, "loop"_a = false, "group"_a = "Effects", "position"_a = nb::none(), "full_distance"_a = 2.0f, "range"_a = 30.0f, "everybody"_a = nb::none())
        .def("stop_sound", [](const PyGame&, oryn::SoundId sound, float fade) { game().stopSound(sound, fade); }, "sound"_a, "fade"_a = 0.05f)
        .def("set_volume", [](const PyGame&, const std::string& group, float volume, float fade) { return game().setVolume(group, finite(volume), fade); },
            "group"_a, "volume"_a, "fade"_a = 0.0f)
        .def("volume", [](const PyGame&, const std::string& group) { return game().volume(group); }, "group"_a)
        .def("view_camera", [](const PyGame&, std::optional<PyEntity> camera, float blend) { game().viewCamera(camera ? camera->get() : oryn::Entity(), blend); },
            "camera"_a.none(), "blend"_a = -1.0f)
        .def("turn_view", [](const PyGame&, const glm::vec3& direction) { game().turnView(finite(direction)); }, "direction"_a)
        .def_prop_ro("scene", [](const PyGame&) { return game().scene(); })
        .def("load_scene", [](const PyGame&, const std::string& file) {
                // Like all files, relative to the script; but the name alone is enough for one beside the current scene.
                const bool path = file.find_first_of("/\\") != std::string::npos;
                if (!game().loadScene(path ? filePath(file) : file)) throw std::runtime_error("there is no scene \"" + file + "\""); }, "file"_a)
        .def("save_game", [](const PyGame&, const std::string& name) {
                if (!game().saveGame(name)) throw nb::value_error(("a saved game cannot be called \"" + name + "\"").c_str()); }, "name"_a)
        .def("load_game", [](const PyGame&, const std::string& name) { return game().loadGame(name); }, "name"_a)
        .def("delete_saved_game", [](const PyGame&, const std::string& name) { return game().deleteSavedGame(name); }, "name"_a)
        .def_prop_ro("saved_games", [](const PyGame&) { return game().savedGames(); })
        .def_prop_rw("data", [](const PyGame&) { return host().sharedData(); }, [](const PyGame&, nb::handle dict) { host().setSharedData(dict); })
        .def_prop_ro("settings", [](const PyGame&) { return PySettings{}; })
        .def_prop_ro("network", [](const PyGame&) { return PyNetwork{}; })
        .def_prop_ro("environment", [](const PyGame&) { return PyEnvironment{}; })
        .def("quit", [](const PyGame&) { game().quit(); })
        .def("log", [](const PyGame&, const std::string& text) { game().log(text); }, "text"_a);

    nb::class_<PyEnvironment>(m, "Environment")
        .def("__getattr__", [](const PyEnvironment&, const std::string& name) {
                checkEnvironment(name);
                const json all = SceneJson::toJson(game().environment(), currentFolder());
                return toPython(all.at(camel(name))); })
        .def("__setattr__", [](const PyEnvironment&, const std::string& name, nb::handle value) {
                checkEnvironment(name);
                Environment env = game().environment();
                std::string warning;
                json        j = toJson(value);
                if (name == "time" && j.is_number()) j = std::fmod(std::fmod(j.get<double>(), 24.0) + 24.0, 24.0);  // 25 is 1 in the morning
                SceneJson::read({{camel(name), j}}, env, currentFolder(), warning);
                if (!warning.empty()) throw std::runtime_error(warning);
                game().setEnvironment(env); }, "name"_a, "value"_a);

    nb::class_<PySettings>(m, "Settings")
        .def("__getitem__", [](const PySettings&, const std::string& name) { settingNamed(name); return toPython(*game().setting(name), false); }, "name"_a)
        .def("__setitem__", [](const PySettings&, const std::string& name, nb::handle value) {
                settingNamed(name);
                std::string problem;
                if (!host().runtime().setSetting(name, settingValue(value), problem)) throw nb::value_error(problem.c_str()); }, "name"_a, "value"_a)
        .def("__contains__", [](const PySettings&, const std::string& name) { const GameSetting* s = game().settings().find(name); return s && s->kind != GameSetting::Kind::Keys; }, "name"_a)
        .def("names", [](const PySettings&) {
                std::vector<std::string> names;
                for (const GameSetting& s : game().settings().all()) if (s.kind != GameSetting::Kind::Keys) names.push_back(s.name);
                return names; })
        .def("can_change", [](const PySettings&, const std::string& name) { const GameSetting* s = game().settings().find(name); return s && s->players; }, "name"_a)
        .def("options", [](const PySettings&, const std::string& name) { return settingNamed(name).options; }, "name"_a)
        .def("text", [](const PySettings&, const std::string& name) { settingNamed(name); return game().settings().text(name); }, "name"_a)
        .def("reset", [](const PySettings&) { game().resetSettings(); })
        .def("key", [](const PySettings&, const std::string& binding) {
                const auto key = game().settings().key(binding, host().runtime().scene().environment.input);
                if (!key) throw nb::key_error(("there is no key \"" + binding + "\" in the input mapping").c_str());
                return std::string(inputSourceName(*key)); }, "binding"_a)
        .def("set_key", [](const PySettings&, const std::string& binding, const std::string& key) {
                InputSource source{};
                if (!findInputSource(key, source)) throw nb::value_error(("there is no key \"" + key + "\"").c_str());
                std::string problem;
                if (!host().runtime().setKey(binding, source, problem)) throw nb::value_error(problem.c_str()); }, "binding"_a, "key"_a);

    nb::class_<network::Player>(m, "NetworkPlayer")
        .def_ro("id", &network::Player::id).def_ro("name", &network::Player::name).def_ro("ping", &network::Player::ping);
    nb::class_<PyNetwork>(m, "Network")
        .def("host", [](const PyNetwork&, const std::string& name) {
                std::string problem;
                if (!game().host(name, problem)) throw std::runtime_error(problem); }, "name"_a = "")
        .def("join", [](const PyNetwork&, const std::string& address, const std::string& name) {
                std::string problem;
                if (!game().join(address, name, problem)) throw std::runtime_error(problem); }, "address"_a, "name"_a = "")
        .def("leave", [](const PyNetwork&) { game().leave(); })
        .def("send", [](const PyNetwork&, const std::string& name, nb::handle data, uint32_t to, bool fast) {
                std::string problem;
                if (!game().send(name, toJson(data).dump(), to, fast, problem)) throw nb::value_error(problem.c_str()); },
             "name"_a, "data"_a.none() = nb::none(), "to"_a = 0, "fast"_a = false)
        .def_prop_ro("state", [](const PyNetwork&) { return std::string(network::stateName(game().session().state())); })
        .def_prop_ro("is_server", [](const PyNetwork&) { return game().server(); })
        .def_prop_ro("is_dedicated", [](const PyNetwork&) { return game().session().dedicated(); })
        .def_prop_rw("open", [](const PyNetwork&) { return game().session().open(); }, [](const PyNetwork&, bool open) { game().setOpen(open); })
        .def("remove", [](const PyNetwork&, uint32_t player) { host().runtime().removePlayer(player); }, "player"_a)
        .def_prop_ro("caller", [](const PyNetwork&) { return host().caller(); })
        .def_prop_ro("me", [](const PyNetwork&) { return game().session().me(); })
        .def_prop_ro("players", [](const PyNetwork&) { return game().session().players(); });

    const auto pair = [](const glm::vec2& v) { return std::pair(v.x, v.y); };
    nb::class_<PyInput>(m, "Input")
        .def("held", [](const PyInput& i, const std::string& a) { return i.get().held(a); }, "action"_a)
        .def("pressed", [](const PyInput& i, const std::string& a) { return i.get().pressed(a); }, "action"_a)
        .def("released", [](const PyInput& i, const std::string& a) { return i.get().released(a); }, "action"_a)
        .def("value", [pair](const PyInput& i, const std::string& a) { return pair(i.get().value(a)); }, "action"_a)
        .def("motion", [pair](const PyInput& i, const std::string& a) { return pair(i.get().motion(a)); }, "action"_a)
        .def("vibrate", [](const PyInput& i, float strong, float weak, float seconds) {
                if (!i.entity || PyEntity{i.entity, i.game}.get().mine()) game().vibrate(finite(strong), finite(weak), finite(seconds)); }, "strong"_a = 0.5f, "weak"_a = 0.5f, "seconds"_a = 0.2f)
        .def_prop_ro("aim", [](const PyInput& i) { return i.get().aim(); });

    m.attr("game")  = nb::cast(PyGame{});
    m.attr("input") = nb::cast(PyInput{});

    static const char kHelpers[] = {
#include "script/Helpers.inc"
        , 0};
    nb::object code = nb::steal(Py_CompileString(kHelpers, "<oryn>", Py_file_input));
    if (!code.is_valid()) nb::raise_python_error();
    nb::dict space = nb::borrow<nb::dict>(m.attr("__dict__"));
    space["__builtins__"] = nb::module_::import_("builtins");
    nb::object result     = nb::steal(PyEval_EvalCode(code.ptr(), space.ptr(), space.ptr()));
    if (!result.is_valid()) nb::raise_python_error();
}
