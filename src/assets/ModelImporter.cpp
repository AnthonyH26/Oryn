#include "assets/ModelImporter.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {

void normalize(ImportedModel& model) {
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
}

}  // namespace

bool isModelFile(const std::string& path) {
    const std::string ext = files::extension(path);
    return ext == ".glb" || ext == ".gltf" || ext == ".obj";
}

bool isTextureFile(const std::string& path) {
    const std::string ext = files::extension(path);
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".ktx2";
}

void importers::note(ImportedModel& model, const std::string& text) {
    if (std::find(model.notes.begin(), model.notes.end(), text) == model.notes.end()) model.notes.push_back(text);
}

ImportedModel importModel(const std::string& path) {
    const std::string ext = files::extension(path);
    ImportedModel     model;
    if (ext == ".obj") model = importers::obj(path);
    else if (ext == ".glb" || ext == ".gltf") model = importers::gltf(path);
    else throw std::runtime_error("models must be .glb, .gltf or .obj files");
    normalize(model);
    return model;
}
