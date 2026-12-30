#include "assets/ModelImporter.h"

#include "assets/Prepared.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {

glm::vec3 normalize(ImportedModel& model) {
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (const Vertex& v : model.data.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    const glm::vec3 size = hi - lo, center = lo + size * 0.5f;
    model.originalSize   = std::max({size.x, size.y, size.z});
    if (!(model.originalSize > 0.0f) || !std::isfinite(model.originalSize)) throw std::runtime_error("the model has no size");
    for (Vertex& v : model.data.vertices) v.position = (v.position - center) / model.originalSize;
    model.halfExtents = size / model.originalSize * 0.5f;

    // The rig works in the space of the file and is converted at the end.
    Rig& rig = model.rig;
    if (rig.empty()) return center;
    const float s = 1.0f / model.originalSize;
    rig.toModel   = glm::mat4(glm::vec4(s, 0, 0, 0), glm::vec4(0, s, 0, 0), glm::vec4(0, 0, s, 0), glm::vec4(-center * s, 1.0f));

    // How far the vertices of each joint are from it, to know how much space a pose takes.
    struct Box {
        glm::vec3 lo{std::numeric_limits<float>::max()}, hi{-std::numeric_limits<float>::max()};
    };
    std::vector<Box> boxes(rig.joints.size());
    auto             each = [&](auto&& f) {
        for (const SkinVertex& v : model.data.skin) {
            const uint16_t joints[] = {v.joints01[0], v.joints01[1], v.joints23[0], v.joints23[1]};
            for (int k = 0; k < 4; ++k) if (v.weights[k]) f(v, joints[k], glm::vec3(rig.joints[joints[k]].inverseBind * glm::vec4(v.position, 1.0f)));
        }
    };
    each([&](const SkinVertex&, size_t j, const glm::vec3& p) {
        boxes[j].lo = glm::min(boxes[j].lo, p);
        boxes[j].hi = glm::max(boxes[j].hi, p);
    });
    for (size_t j = 0; j < boxes.size(); ++j) if (boxes[j].lo.x <= boxes[j].hi.x) rig.joints[j].center = (boxes[j].lo + boxes[j].hi) * 0.5f;
    each([&](const SkinVertex& v, size_t j, const glm::vec3& p) {
        float morphed = 0.0f;
        for (uint32_t m = 0; m < v.morphCount; ++m) morphed += glm::length(glm::mat3(rig.joints[j].inverseBind) * model.data.morphs[v.firstMorph + m].position);
        rig.joints[j].radius = std::max(rig.joints[j].radius, glm::distance(p, rig.joints[j].center) + morphed);
    });
    return center;
}

template <typename T>
int indexOf(const std::vector<T>& list, const std::string& name) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const T& x) { return x.name == name; });
    return it == list.end() ? -1 : static_cast<int>(it - list.begin());
}

}  // namespace

int Rig::findNode(const std::string& name) const { return indexOf(nodes, name); }
int Rig::findClip(const std::string& name) const { return indexOf(clips, name); }
int Rig::findMorph(const std::string& name) const {
    const auto it = std::find(morphs.begin(), morphs.end(), name);
    return it == morphs.end() ? -1 : static_cast<int>(it - morphs.begin());
}

PartPath splitPart(const std::string& path) {
    for (size_t at = path.find('#'); at != std::string::npos; at = path.find('#', at + 1)) {
        const std::string file = path.substr(0, at), ext = files::extension(file);
        if (ext == ".glb" || ext == ".gltf") return {file, path.substr(at + 1)};
    }
    return {path, ""};
}

ImportedParts importParts(const std::string& path) {
    if (prepared::isFile(path)) {
        ImportedParts parts = prepared::readParts(files::read(path));
        for (ImportedTexture& t : parts.textures) t.image.file = path;
        parts.sources       = {files::stamp(path)};
        return parts;
    }
    const std::string ext = files::extension(path);
    if (ext != ".glb" && ext != ".gltf") throw std::runtime_error("only .glb and .gltf files have parts");
    ImportedParts parts = importers::gltfParts(path);
    for (ImportedParts::Mesh& m : parts.meshes) {
        try {
            if (!m.model.data.indices.empty()) m.center = normalize(m.model);
        } catch (const std::exception&) {
            m.model = {};  // a single point
        }
    }
    for (ImportedParts::Node& n : parts.nodes) if (n.mesh >= 0 && parts.meshes[static_cast<size_t>(n.mesh)].model.data.indices.empty()) n.mesh = -1;
    if (std::ranges::none_of(parts.nodes, [](const ImportedParts::Node& n) { return n.mesh >= 0; })) throw std::runtime_error("the file contains no triangles");
    return parts;
}

bool isModelFile(const std::string& path) {
    const std::string ext = files::extension(splitPart(path).file);
    return ext == ".glb" || ext == ".gltf" || ext == ".obj";
}

bool isTextureFile(const std::string& path) {
    const std::string ext = files::extension(path);
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".tga" || ext == ".bmp" || ext == ".ktx2" || ext == ".hdr";
}

void importers::note(ImportedModel& model, const std::string& text) {
    if (std::find(model.notes.begin(), model.notes.end(), text) == model.notes.end()) model.notes.push_back(text);
}

ImportedModel importClips(const std::string& path) {
    if (prepared::isFile(path)) {
        ImportedModel model = prepared::readClips(files::read(path));
        model.sources       = {files::stamp(path)};
        return model;
    }
    const std::string ext = files::extension(path);
    if (ext != ".glb" && ext != ".gltf") throw std::runtime_error("animations must be in .glb or .gltf files");
    return importers::gltf(path, true);
}

ImportedModel importModel(const std::string& path) {
    if (prepared::isFile(path)) {
        ImportedModel model = prepared::readModel(files::read(path));
        for (ImportedTexture& t : model.textures) t.image.file = path;
        model.sources       = {files::stamp(path)};
        return model;
    }
    const std::string ext = files::extension(path);
    ImportedModel     model;
    if (ext == ".obj") model = importers::obj(path);
    else if (ext == ".glb" || ext == ".gltf") model = importers::gltf(path);
    else throw std::runtime_error("models must be .glb, .gltf or .obj files");
    normalize(model);
    return model;
}
