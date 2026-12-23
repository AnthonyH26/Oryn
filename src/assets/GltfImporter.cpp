// glTF 2.0 (.gltf with separate or embedded files, and .glb).
#include "assets/Compression.h"
#include "assets/ModelImporter.h"
#include "core/Jobs.h"

#include <cgltf.h>

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>

namespace {

constexpr size_t kMaxVertices = 20'000'000;
constexpr size_t kMaxDecompressed = size_t(2) << 30;  // bytes

const char* resultText(cgltf_result r) {
    switch (r) {
        case cgltf_result_data_too_short: return "the file is incomplete";
        case cgltf_result_unknown_format: return "the file is not glTF";
        case cgltf_result_invalid_json: return "the file is damaged (invalid JSON)";
        case cgltf_result_invalid_gltf: return "the file breaks the glTF rules";
        case cgltf_result_legacy_gltf: return "glTF 1.0 is not supported; export the model as glTF 2.0";
        case cgltf_result_out_of_memory: return "not enough memory";
        default: return "the file could not be read";
    }
}

std::vector<uint8_t> decodeBase64(const char* text) {
    std::vector<uint8_t> out;
    uint32_t             bits = 0;
    int                  count = 0;
    for (; *text && *text != '='; ++text) {
        const char c = *text;
        const int  v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                     : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (v < 0) throw std::runtime_error("the file contains damaged embedded data");
        bits = bits << 6 | static_cast<uint32_t>(v);
        if (++count == 4) {
            out.insert(out.end(), {uint8_t(bits >> 16), uint8_t(bits >> 8), uint8_t(bits)});
            bits = 0;
            count = 0;
        }
    }
    if (count == 3) out.insert(out.end(), {uint8_t(bits >> 10), uint8_t(bits >> 2)});
    if (count == 2) out.push_back(uint8_t(bits >> 4));
    return out;
}

class Importer {
public:
    explicit Importer(const std::string& path) : path_(path) {}

    ImportedModel run() {
        model_.sources.push_back(files::stamp(path_));
        file_ = files::read(path_);
        cgltf_options options{};
        cgltf_data*   raw = nullptr;
        check(cgltf_parse(&options, file_.data(), file_.size(), &raw));
        data_.reset(raw);
        checkExtensions();
        readMeshoptExtension();
        loadBuffers();
        decompressViews();
        check(cgltf_validate(raw));
        decompressDraco();

        readMaterials();
        decodeImages();
        readNodes();
        if (data_->animations_count) importers::note(model_, "animations are not supported; the model is shown in its default pose");
        if (model_.data.indices.empty()) throw std::runtime_error("the file contains no triangles");
        return std::move(model_);
    }

private:
    struct Free {
        void operator()(cgltf_data* d) const { cgltf_free(d); }
    };

    static void check(cgltf_result r) {
        if (r != cgltf_result_success) throw std::runtime_error(resultText(r));
    }

    void checkExtensions() {
        // Everything else that is *required* changes how the data has to be read, so guessing would show garbage.
        static const char* const kKnown[] = {
            "KHR_materials_unlit", "KHR_materials_emissive_strength", "KHR_materials_pbrSpecularGlossiness", "KHR_texture_transform",
            "KHR_mesh_quantization", "KHR_lights_punctual", "KHR_materials_clearcoat", "KHR_materials_transmission",
            "KHR_materials_volume", "KHR_materials_ior", "KHR_materials_specular", "KHR_materials_sheen",
            "KHR_draco_mesh_compression", "EXT_meshopt_compression", "KHR_meshopt_compression", "KHR_texture_basisu",
            "KHR_materials_iridescence", "KHR_materials_anisotropy", "KHR_materials_dispersion", "KHR_materials_variants"};
        for (size_t i = 0; i < data_->extensions_required_count; ++i) {
            const std::string name = data_->extensions_required[i];
            if (std::find(std::begin(kKnown), std::end(kKnown), name) != std::end(kKnown)) continue;
            throw std::runtime_error("the file needs the glTF extension " + name + ", which is not supported");
        }
    }

    // Reads a file named by the glTF file, or data embedded in the URI.
    std::vector<uint8_t> readUri(const char* uri) {
        if (std::strncmp(uri, "data:", 5) == 0) {
            const char* comma = std::strchr(uri, ',');
            if (!comma || comma - uri < 7 || std::strncmp(comma - 7, ";base64", 7) != 0) throw std::runtime_error("the file contains damaged embedded data");
            return decodeBase64(comma + 1);
        }
        std::string name = uri;
        name.resize(cgltf_decode_uri(name.data()));
        if (name.find("://") != std::string::npos) throw std::runtime_error("the file refers to the internet, which is not supported");
        const std::string full = files::normalized(files::toUtf8(files::toPath(path_).parent_path() / files::toPath(name)));
        // Listed even if it is missing, so that the model is imported again when it appears.
        if (std::none_of(model_.sources.begin(), model_.sources.end(), [&](const files::Stamp& s) { return s.path == full; })) {
            model_.sources.push_back(files::stamp(full));
        }
        return files::read(full);
    }

    // cgltf knows EXT_meshopt_compression, but not yet its successor KHR_meshopt_compression, which has the same layout.
    void readMeshoptExtension() {
        for (size_t i = 0; i < data_->buffer_views_count; ++i) {
            cgltf_buffer_view& view = data_->buffer_views[i];
            for (size_t e = 0; e < view.extensions_count; ++e) {
                if (!view.extensions[e].name || !view.extensions[e].data || std::strcmp(view.extensions[e].name, "KHR_meshopt_compression") != 0) continue;
                const auto        j      = nlohmann::json::parse(view.extensions[e].data);
                const size_t      buffer = j.at("buffer").get<size_t>();
                const std::string mode = j.at("mode").get<std::string>(), filter = j.value("filter", "NONE");
                if (buffer >= data_->buffers_count) throw std::runtime_error("the file breaks the glTF rules");
                cgltf_meshopt_compression& mc = view.meshopt_compression;
                mc.buffer = &data_->buffers[buffer];
                mc.offset = j.value("byteOffset", size_t(0));
                mc.size   = j.at("byteLength").get<size_t>();
                mc.stride = j.at("byteStride").get<size_t>();
                mc.count  = j.at("count").get<size_t>();
                mc.mode   = mode == "ATTRIBUTES" ? cgltf_meshopt_compression_mode_attributes : mode == "TRIANGLES" ? cgltf_meshopt_compression_mode_triangles
                          : mode == "INDICES" ? cgltf_meshopt_compression_mode_indices : cgltf_meshopt_compression_mode_invalid;
                mc.filter = filter == "OCTAHEDRAL" ? cgltf_meshopt_compression_filter_octahedral : filter == "QUATERNION" ? cgltf_meshopt_compression_filter_quaternion
                          : filter == "EXPONENTIAL" ? cgltf_meshopt_compression_filter_exponential : cgltf_meshopt_compression_filter_none;
                if (filter == "COLOR") colorViews_.insert(i);
                else if (filter != "NONE" && mc.filter == cgltf_meshopt_compression_filter_none) throw std::runtime_error("the file uses an unknown compression filter");
                view.has_meshopt_compression = 1;
            }
        }
    }

    void decompressViews() {
        size_t total = 0;
        for (size_t i = 0; i < data_->buffer_views_count; ++i) {
            cgltf_buffer_view& view = data_->buffer_views[i];
            if (!view.has_meshopt_compression) continue;
            const cgltf_meshopt_compression& mc = view.meshopt_compression;
            if (!mc.buffer || !mc.buffer->data || mc.offset > mc.buffer->size || mc.size > mc.buffer->size - mc.offset) throw std::runtime_error("the file is incomplete");
            if (mc.mode == cgltf_meshopt_compression_mode_invalid || mc.stride == 0 || mc.count > view.size / mc.stride) {
                throw std::runtime_error("the file breaks the rules for compressed geometry");
            }
            if (view.size > kMaxDecompressed - total) throw std::runtime_error("the model is too large");
            total += view.size;
            view.data = std::calloc(std::max<size_t>(view.size, 1), 1);  // released by cgltf_free
            if (!view.data) throw std::bad_alloc();
            using namespace compression;
            const MeshoptMode   mode   = mc.mode == cgltf_meshopt_compression_mode_attributes ? MeshoptMode::Attributes
                                       : mc.mode == cgltf_meshopt_compression_mode_triangles ? MeshoptMode::Triangles : MeshoptMode::Indices;
            const MeshoptFilter filter = colorViews_.count(i) ? MeshoptFilter::Color
                                       : mc.filter == cgltf_meshopt_compression_filter_octahedral ? MeshoptFilter::Octahedral
                                       : mc.filter == cgltf_meshopt_compression_filter_quaternion ? MeshoptFilter::Quaternion
                                       : mc.filter == cgltf_meshopt_compression_filter_exponential ? MeshoptFilter::Exponential : MeshoptFilter::None;
            decodeMeshopt(view.data, mc.count, mc.stride, mode, filter, static_cast<const uint8_t*>(mc.buffer->data) + mc.offset, mc.size);
        }
    }

    // A copy of an accessor that reads from `bytes` instead.
    cgltf_accessor* replaced(const cgltf_accessor& original, size_t count, std::vector<uint8_t> bytes) {
        cgltf_accessor& a    = accessors_.emplace_back(original);
        auto&           data = decompressed_.emplace_back(std::move(bytes));
        auto&           view = views_.emplace_back();
        view.data   = data.data();
        view.size   = data.size();
        a.buffer_view = &view;
        a.offset      = 0;
        a.count       = count;
        a.stride      = cgltf_calc_size(a.type, a.component_type);
        a.is_sparse   = 0;
        return &a;
    }

    void decompressDraco() {
        using compression::DracoMesh;
        for (size_t m = 0; m < data_->meshes_count; ++m) {
            for (size_t i = 0; i < data_->meshes[m].primitives_count; ++i) {
                cgltf_primitive& p = data_->meshes[m].primitives[i];
                if (!p.has_draco_mesh_compression) continue;
                // If compression is optional, the file also has the plain data.
                const cgltf_accessor* position = cgltf_find_accessor(&p, cgltf_attribute_type_position, 0);
                if (position && position->buffer_view && p.indices && p.indices->buffer_view) continue;

                const auto&    draco = p.draco_mesh_compression;
                const uint8_t* bytes = draco.buffer_view ? cgltf_buffer_view_data(draco.buffer_view) : nullptr;
                if (!bytes) throw std::runtime_error("the file is incomplete");
                const DracoMesh mesh(bytes, draco.buffer_view->size, kMaxVertices);
                for (size_t k = 0; k < p.attributes_count; ++k) {
                    cgltf_attribute& a = p.attributes[k];
                    for (size_t d = 0; d < draco.attributes_count; ++d) {
                        if (std::strcmp(draco.attributes[d].name, a.name) != 0) continue;
                        DracoMesh::Type type;
                        switch (a.data->component_type) {
                            case cgltf_component_type_r_8: type = DracoMesh::Type::Int8; break;
                            case cgltf_component_type_r_8u: type = DracoMesh::Type::Uint8; break;
                            case cgltf_component_type_r_16: type = DracoMesh::Type::Int16; break;
                            case cgltf_component_type_r_16u: type = DracoMesh::Type::Uint16; break;
                            case cgltf_component_type_r_32u: type = DracoMesh::Type::Uint32; break;
                            default: type = DracoMesh::Type::Float; break;
                        }
                        // cgltf takes the ids of Draco attributes for accessor indices.
                        const auto id = static_cast<uint32_t>(cgltf_accessor_index(data_.get(), draco.attributes[d].data));
                        a.data        = replaced(*a.data, mesh.points(), mesh.attribute(id, type, cgltf_num_components(a.data->type)));
                        break;
                    }
                    if (a.data->count != mesh.points()) throw std::runtime_error("the compressed geometry does not match its description");
                }
                const auto           indices = mesh.indices();
                std::vector<uint8_t> raw(indices.size() * sizeof(uint32_t));
                if (!raw.empty()) std::memcpy(raw.data(), indices.data(), raw.size());
                cgltf_accessor plain{};
                plain.type           = cgltf_type_scalar;
                plain.component_type = cgltf_component_type_r_32u;
                p.indices            = replaced(plain, indices.size(), std::move(raw));
                p.type               = cgltf_primitive_type_triangles;
            }
        }
    }

    void loadBuffers() {
        // Buffers that only stand in for decompressed data have no contents.
        std::set<const cgltf_buffer*> used;
        for (size_t i = 0; i < data_->buffer_views_count; ++i) {
            const cgltf_buffer_view& v = data_->buffer_views[i];
            used.insert(v.has_meshopt_compression ? v.meshopt_compression.buffer : v.buffer);
        }
        buffers_.resize(data_->buffers_count);
        for (size_t i = 0; i < data_->buffers_count; ++i) {
            cgltf_buffer& b = data_->buffers[i];
            if (!used.count(&b)) continue;
            if (b.uri) {
                buffers_[i] = readUri(b.uri);
                if (buffers_[i].size() < b.size) throw std::runtime_error("the file \"" + std::string(b.uri).substr(0, 80) + "\" is incomplete");
                b.data = buffers_[i].data();
            } else if (i == 0 && data_->bin) {
                if (data_->bin_size < b.size) throw std::runtime_error("the file is incomplete");
                b.data = const_cast<void*>(data_->bin);
            } else {
                throw std::runtime_error("the file contains no geometry data");
            }
            b.data_free_method = cgltf_data_free_method_none;
        }
    }

    // --- Materials ---

    int texture(const cgltf_texture_view& view, bool srgb) {
        if (!view.texture) return -1;
        const cgltf_image* source = view.texture->image ? view.texture->image : view.texture->basisu_image;
        if (!source) {
            importers::note(model_, "textures in the WebP format are not supported");
            return -1;
        }
        SamplerDesc sampler;
        if (const cgltf_sampler* s = view.texture->sampler) {
            auto wrap = [](cgltf_wrap_mode m) {
                return m == cgltf_wrap_mode_clamp_to_edge ? SamplerDesc::Clamp : m == cgltf_wrap_mode_mirrored_repeat ? SamplerDesc::Mirror : SamplerDesc::Repeat;
            };
            sampler = {wrap(s->wrap_s), wrap(s->wrap_t), s->mag_filter == cgltf_filter_type_nearest};
        }
        const size_t image = cgltf_image_index(data_.get(), source);
        const auto   key   = std::make_tuple(image, srgb, int(sampler.wrapU), int(sampler.wrapV), sampler.nearest);
        const auto [it, added] = textureIds_.try_emplace(key, static_cast<int>(model_.textures.size()));
        if (added) {
            const cgltf_image& im = *source;
            model_.textures.push_back({im.name ? im.name : "Image " + std::to_string(image), {}, srgb, sampler});
            textureImages_.push_back(image);
        }
        return it->second;
    }

    void readMaterials() {
        for (size_t i = 0; i < data_->materials_count; ++i) {
            const cgltf_material& in = data_->materials[i];
            Material              m;
            m.name = in.name && *in.name ? in.name : "Material " + std::to_string(i + 1);
            const cgltf_texture_view* main = nullptr;  // decides which texture coordinates are used
            if (in.has_pbr_metallic_roughness) {
                const auto& p  = in.pbr_metallic_roughness;
                m.baseColor    = glm::make_vec4(p.base_color_factor);
                m.metallic     = p.metallic_factor;
                m.roughness    = p.roughness_factor;
                m.baseColorMap = texture(p.base_color_texture, true);
                m.metallicRoughnessMap = texture(p.metallic_roughness_texture, false);
                main           = p.base_color_texture.texture ? &p.base_color_texture : p.metallic_roughness_texture.texture ? &p.metallic_roughness_texture : nullptr;
            } else if (in.has_pbr_specular_glossiness) {
                const auto& p  = in.pbr_specular_glossiness;
                m.baseColor    = glm::make_vec4(p.diffuse_factor);
                m.metallic     = 0.0f;
                m.roughness    = 1.0f - p.glossiness_factor;
                m.baseColorMap = texture(p.diffuse_texture, true);
                main           = p.diffuse_texture.texture ? &p.diffuse_texture : nullptr;
                importers::note(model_, "specular/glossiness materials are approximated");
            }
            m.normalMap    = texture(in.normal_texture, false);
            m.occlusionMap = texture(in.occlusion_texture, false);
            m.emissiveMap  = texture(in.emissive_texture, true);
            if (m.normalMap >= 0) m.normalScale = in.normal_texture.scale;
            if (m.occlusionMap >= 0) m.occlusionStrength = in.occlusion_texture.scale;
            m.emissive    = glm::make_vec3(in.emissive_factor) * (in.has_emissive_strength ? in.emissive_strength.emissive_strength : 1.0f);
            m.alphaMode   = in.alpha_mode == cgltf_alpha_mode_mask ? AlphaMode::Mask : in.alpha_mode == cgltf_alpha_mode_blend ? AlphaMode::Blend : AlphaMode::Opaque;
            m.alphaCutoff = in.alpha_cutoff;
            m.unlit       = in.unlit;
            if (in.has_transmission && in.transmission.transmission_factor > 0.0f && m.alphaMode == AlphaMode::Opaque) {
                m.alphaMode = AlphaMode::Blend;  // glass: see-through instead of refracting
                m.baseColor.a *= 1.0f - 0.75f * std::min(in.transmission.transmission_factor, 1.0f);
                importers::note(model_, "glass is approximated by transparency");
            }

            // The mesh has one set of texture coordinates, which has to serve all the material's textures.
            UvSource uv;
            for (const cgltf_texture_view* v : {main, &in.normal_texture, &in.occlusion_texture, &in.emissive_texture}) {
                if (!v || !v->texture) continue;
                const UvSource own = uvSource(*v);
                if (!uv.used) uv = own;
                else if (!(own == uv)) importers::note(model_, "some textures use other texture coordinates than the colour, and may be misplaced");
            }
            model_.materials.push_back(m);
            uvSources_.push_back(uv);
        }
    }

    struct UvSource {
        bool      used = false;
        int       set  = 0;
        glm::vec2 offset{0.0f}, scale{1.0f};
        float     rotation = 0.0f;
        bool      operator==(const UvSource&) const = default;

        glm::vec2 apply(glm::vec2 uv) const {
            uv *= scale;
            const float c = std::cos(rotation), s = std::sin(rotation);
            return glm::vec2(c * uv.x + s * uv.y, -s * uv.x + c * uv.y) + offset;
        }
    };

    static UvSource uvSource(const cgltf_texture_view& v) {
        UvSource s{true, v.texcoord};
        if (v.has_transform) {
            s.offset   = {v.transform.offset[0], v.transform.offset[1]};
            s.scale    = {v.transform.scale[0], v.transform.scale[1]};
            s.rotation = v.transform.rotation;
            if (v.transform.has_texcoord) s.set = v.transform.texcoord;
        }
        return s;
    }

    // Decodes each image once, in parallel. A broken image leaves its texture out instead of failing the model.
    void decodeImages() {
        std::map<size_t, std::vector<uint8_t>> external;
        std::map<size_t, std::string>          problems;
        struct Encoded {
            size_t         image;
            const uint8_t* bytes;
            size_t         size;
            Image          decoded;
            std::string    error;
        };
        std::vector<Encoded> encoded;
        std::set<size_t>     pending;
        for (size_t image : textureImages_) {
            if (pending.count(image) || problems.count(image)) continue;
            const cgltf_image& im = data_->images[image];
            try {
                const uint8_t* bytes = nullptr;
                size_t         size  = 0;
                if (im.buffer_view) {
                    bytes = cgltf_buffer_view_data(im.buffer_view);
                    size  = im.buffer_view->size;
                } else if (im.uri) {
                    auto& file = external[image] = readUri(im.uri);
                    bytes      = file.data();
                    size       = file.size();
                }
                if (!bytes) throw std::runtime_error("it has no data");
                encoded.push_back({image, bytes, size, {}, {}});
                pending.insert(image);
            } catch (const std::exception& e) {
                problems[image] = e.what();
            }
        }
        std::map<size_t, Image> images;
        jobs::parallelFor(encoded.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                try {
                    encoded[i].decoded = decodeImage(encoded[i].bytes, encoded[i].size);
                } catch (const std::exception& e) {
                    encoded[i].error = *e.what() ? e.what() : "it could not be decoded";
                }
            }
        });
        for (Encoded& e : encoded) {
            if (e.error.empty()) images[e.image] = std::move(e.decoded);
            else problems[e.image] = e.error;
        }
        std::map<size_t, int> remaining;
        for (size_t image : textureImages_) ++remaining[image];
        for (size_t t = 0; t < textureImages_.size(); ++t) {
            const size_t image = textureImages_[t];
            if (const auto p = problems.find(image); p != problems.end()) {
                importers::note(model_, "the texture \"" + model_.textures[t].name + "\" is missing: " + p->second);
                model_.textures[t].image = {1, 1, {255, 255, 255, 255}};
                for (Material& m : model_.materials) if (m.normalMap == static_cast<int>(t)) m.normalMap = -1;
            } else if (--remaining[image] == 0) {
                model_.textures[t].image = std::move(images[image]);
            } else {
                model_.textures[t].image = images[image];
            }
        }
    }

    // --- Geometry ---

    void readNodes() {
        world_.assign(data_->nodes_count, glm::mat4(1.0f));
        std::vector<const cgltf_node*> meshNodes;
        std::vector<char>              visited(data_->nodes_count, 0);
        // Depth first, without recursion because the file decides the depth.
        std::vector<std::pair<const cgltf_node*, glm::mat4>> stack;
        const cgltf_scene* scene = data_->scene ? data_->scene : data_->scenes_count ? &data_->scenes[0] : nullptr;
        if (scene) for (size_t i = 0; i < scene->nodes_count; ++i) stack.emplace_back(scene->nodes[i], glm::mat4(1.0f));
        else for (size_t i = 0; i < data_->nodes_count; ++i) if (!data_->nodes[i].parent) stack.emplace_back(&data_->nodes[i], glm::mat4(1.0f));
        while (!stack.empty()) {
            const auto [node, parent] = stack.back();
            stack.pop_back();
            const size_t index = cgltf_node_index(data_.get(), node);
            if (visited[index]) continue;
            visited[index] = 1;
            glm::mat4 local;
            cgltf_node_transform_local(node, glm::value_ptr(local));
            world_[index] = parent * local;
            if (node->mesh) meshNodes.push_back(node);
            for (size_t i = 0; i < node->children_count; ++i) stack.emplace_back(node->children[i], world_[index]);
        }

        // Group the triangles by material: one part, and so one draw call, for each.
        std::map<int, std::vector<uint32_t>> indices;
        for (const cgltf_node* node : meshNodes) {
            for (size_t i = 0; i < node->mesh->primitives_count; ++i) readPrimitive(*node, node->mesh->primitives[i], indices);
        }
        const int fallback = static_cast<int>(model_.materials.size());
        if (indices.count(-1)) {
            Material m;
            m.name     = "Default";
            m.metallic = 0.0f;  // the glTF default is metal, which hardly anyone means
            m.roughness = 0.8f;
            model_.materials.push_back(m);
        }
        for (const auto& [material, list] : indices) {
            model_.data.parts.push_back({static_cast<uint32_t>(model_.data.indices.size()), static_cast<uint32_t>(list.size()), material < 0 ? fallback : material});
            model_.data.indices.insert(model_.data.indices.end(), list.begin(), list.end());
        }
    }

    static std::vector<float> floats(const cgltf_accessor& a, size_t components) {
        std::vector<float> out(a.count * components, 0.0f);
        const size_t       own = cgltf_num_components(a.type);
        if (own == components) {
            cgltf_accessor_unpack_floats(&a, out.data(), out.size());
        } else {
            std::vector<float> all(a.count * own);
            cgltf_accessor_unpack_floats(&a, all.data(), all.size());
            for (size_t i = 0; i < a.count; ++i) for (size_t c = 0; c < std::min(own, components); ++c) out[i * components + c] = all[i * own + c];
        }
        return out;
    }

    void readPrimitive(const cgltf_node& node, const cgltf_primitive& p, std::map<int, std::vector<uint32_t>>& out) {
        if (p.type != cgltf_primitive_type_triangles && p.type != cgltf_primitive_type_triangle_strip && p.type != cgltf_primitive_type_triangle_fan) {
            importers::note(model_, "points and lines are not supported");
            return;
        }
        if (p.targets_count) importers::note(model_, "morph targets are not supported");
        const cgltf_accessor* position = cgltf_find_accessor(&p, cgltf_attribute_type_position, 0);
        if (!position || position->count == 0) return;
        const size_t count = position->count;
        if (model_.data.vertices.size() + count > kMaxVertices) throw std::runtime_error("the model has too many vertices");

        const int      material = p.material ? static_cast<int>(cgltf_material_index(data_.get(), p.material)) : -1;
        const UvSource uv       = material >= 0 ? uvSources_[size_t(material)] : UvSource{};
        const cgltf_accessor* normal  = cgltf_find_accessor(&p, cgltf_attribute_type_normal, 0);
        const cgltf_accessor* tangent = cgltf_find_accessor(&p, cgltf_attribute_type_tangent, 0);
        const cgltf_accessor* coords  = cgltf_find_accessor(&p, cgltf_attribute_type_texcoord, uv.set);
        const cgltf_accessor* color   = cgltf_find_accessor(&p, cgltf_attribute_type_color, 0);
        const cgltf_accessor* joints  = node.skin ? cgltf_find_accessor(&p, cgltf_attribute_type_joints, 0) : nullptr;
        const cgltf_accessor* weights = node.skin ? cgltf_find_accessor(&p, cgltf_attribute_type_weights, 0) : nullptr;

        std::vector<Vertex> v(count);
        const auto          pos = floats(*position, 3);
        for (size_t i = 0; i < count; ++i) v[i].position = glm::make_vec3(&pos[i * 3]);
        if (normal) {
            const auto n = floats(*normal, 3);
            for (size_t i = 0; i < count; ++i) v[i].normal = glm::make_vec3(&n[i * 3]);
        }
        if (tangent && normal && uv.rotation == 0.0f && uv.scale.x > 0.0f && uv.scale.y > 0.0f) {
            const auto t = floats(*tangent, 4);
            for (size_t i = 0; i < count; ++i) v[i].tangent = glm::make_vec4(&t[i * 4]);
        }
        if (coords) {
            const auto t = floats(*coords, 2);
            for (size_t i = 0; i < count; ++i) v[i].uv = uv.apply(glm::make_vec2(&t[i * 2]));
        }
        if (color) {
            const bool alpha = color->type == cgltf_type_vec4;
            const auto c     = floats(*color, 4);
            for (size_t i = 0; i < count; ++i) v[i].setColor({c[i * 4], c[i * 4 + 1], c[i * 4 + 2], alpha ? c[i * 4 + 3] : 1.0f});
        }

        // Place the vertices: skinned ones by their joints (in the default pose), others by their node.
        const glm::mat4 world   = world_[cgltf_node_index(data_.get(), &node)];
        bool            skinned = joints && weights && joints->count == count && weights->count == count;
        if (skinned) {
            const cgltf_skin&      skin = *node.skin;
            std::vector<glm::mat4> matrices(skin.joints_count);
            for (size_t j = 0; j < skin.joints_count; ++j) {
                glm::mat4 inverseBind(1.0f);
                if (skin.inverse_bind_matrices) cgltf_accessor_read_float(skin.inverse_bind_matrices, j, glm::value_ptr(inverseBind), 16);
                matrices[j] = world_[cgltf_node_index(data_.get(), skin.joints[j])] * inverseBind;
            }
            const auto w = floats(*weights, 4);
            for (size_t i = 0; i < count; ++i) {
                cgltf_uint index[4] = {};
                cgltf_accessor_read_uint(joints, i, index, 4);
                glm::mat4 m(0.0f);
                float     total = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    if (index[k] >= matrices.size() || w[i * 4 + size_t(k)] <= 0.0f) continue;
                    m += matrices[index[k]] * w[i * 4 + size_t(k)];
                    total += w[i * 4 + size_t(k)];
                }
                place(v[i], total > 0.0f ? m / total : world);
            }
        } else {
            for (Vertex& x : v) place(x, world);
        }

        // Triangles.
        std::vector<uint32_t> source(p.indices ? p.indices->count : count), list;
        for (size_t i = 0; i < source.size(); ++i) {
            source[i] = p.indices ? static_cast<uint32_t>(cgltf_accessor_read_index(p.indices, i)) : static_cast<uint32_t>(i);
            if (source[i] >= count) throw std::runtime_error("the file breaks the glTF rules (index out of range)");
        }
        if (p.type == cgltf_primitive_type_triangles) {
            source.resize(source.size() / 3 * 3);
            list = std::move(source);
        } else {
            const bool fan = p.type == cgltf_primitive_type_triangle_fan;
            for (size_t i = 2; i < source.size(); ++i) {
                if (fan) list.insert(list.end(), {source[0], source[i - 1], source[i]});
                else if (i % 2 == 0) list.insert(list.end(), {source[i - 2], source[i - 1], source[i]});
                else list.insert(list.end(), {source[i - 1], source[i - 2], source[i]});
            }
        }
        if (!skinned && glm::determinant(glm::mat3(world)) < 0.0f) {  // mirrored: keep the winding counter-clockwise
            for (size_t i = 0; i + 2 < list.size(); i += 3) std::swap(list[i + 1], list[i + 2]);
        }
        if (!normal) {  // glTF asks for flat shading
            std::vector<Vertex> flat;
            flat.reserve(list.size());
            for (size_t i = 0; i + 2 < list.size(); i += 3) {
                const Vertex a = v[list[i]], b = v[list[i + 1]], c = v[list[i + 2]];
                const glm::vec3 n   = glm::cross(b.position - a.position, c.position - a.position);
                const float     len = glm::length(n);
                for (Vertex x : {a, b, c}) {
                    x.normal = len > 0.0f ? n / len : glm::vec3(0, 1, 0);
                    flat.push_back(x);
                }
            }
            v = std::move(flat);
            for (size_t i = 0; i < list.size(); ++i) list[i] = static_cast<uint32_t>(i);
        }

        const auto base = static_cast<uint32_t>(model_.data.vertices.size());
        model_.data.vertices.insert(model_.data.vertices.end(), v.begin(), v.end());
        auto& target = out[material];
        for (uint32_t i : list) target.push_back(base + i);
    }

    static void place(Vertex& v, const glm::mat4& m) {
        v.position = glm::vec3(m * glm::vec4(v.position, 1.0f));
        if (!std::isfinite(v.position.x) || !std::isfinite(v.position.y) || !std::isfinite(v.position.z)) throw std::runtime_error("the model contains invalid positions");
        const glm::mat3 linear(m);
        // The cofactor matrix is the inverse transpose up to a factor, and also works for flattened objects.
        const glm::mat3 cofactor(glm::cross(linear[1], linear[2]), glm::cross(linear[2], linear[0]), glm::cross(linear[0], linear[1]));
        const float     mirror = glm::determinant(linear) < 0.0f ? -1.0f : 1.0f;
        const glm::vec3 n      = cofactor * v.normal * mirror;
        const float     nl     = glm::length(n);
        v.normal               = nl > 0.0f && std::isfinite(nl) ? n / nl : glm::vec3(0, 1, 0);
        if (v.tangent.w != 0.0f) {
            const glm::vec3 t  = linear * glm::vec3(v.tangent);
            const float     tl = glm::length(t);
            v.tangent          = tl > 0.0f && std::isfinite(tl) ? glm::vec4(t / tl, v.tangent.w * mirror) : glm::vec4(0.0f);
        }
    }

    std::string                              path_;
    std::vector<uint8_t>                     file_;
    std::vector<std::vector<uint8_t>>        buffers_;
    std::unique_ptr<cgltf_data, Free>        data_;
    std::set<size_t>                         colorViews_;    // buffer views with the COLOR filter, which cgltf lacks
    std::deque<std::vector<uint8_t>>         decompressed_;  // Draco: the data, and what makes it look uncompressed
    std::deque<cgltf_buffer_view>            views_;
    std::deque<cgltf_accessor>               accessors_;
    ImportedModel                            model_;
    std::map<std::tuple<size_t, bool, int, int, bool>, int> textureIds_;
    std::vector<size_t>                      textureImages_;  // image index of each texture
    std::vector<UvSource>                    uvSources_;      // per material
    std::vector<glm::mat4>                   world_;          // per node
};

}  // namespace

ImportedModel importers::gltf(const std::string& path) { return Importer(path).run(); }
