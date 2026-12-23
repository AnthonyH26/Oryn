#include "assets/Compression.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <basisu_transcoder.h>
#include <draco/compression/decode.h>
#include <meshoptimizer.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>

namespace compression {

// ---------------------------------------------------------------------------
// KTX2
// ---------------------------------------------------------------------------

bool isKtx2(const uint8_t* data, size_t size) {
    static constexpr uint8_t kMagic[12] = {0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'};
    return size >= sizeof(kMagic) && std::memcmp(data, kMagic, sizeof(kMagic)) == 0;
}

Image decodeKtx2(const uint8_t* data, size_t size) {
    static std::once_flag once;
    std::call_once(once, [] { basist::basisu_transcoder_init(); });

    if (size > UINT32_MAX) throw std::runtime_error("the image is too large");
    basist::ktx2_transcoder ktx;
    if (!ktx.init(data, static_cast<uint32_t>(size))) throw std::runtime_error("the KTX2 image is damaged, or not in a Basis Universal format");
    if (ktx.is_hdr()) throw std::runtime_error("HDR images are not supported");
    if (ktx.get_faces() != 1 || ktx.get_layers() > 1) throw std::runtime_error("cube maps and texture arrays are not supported");
    if (std::max(ktx.get_width(), ktx.get_height()) > 16384) throw std::runtime_error("the image is too large");

    // The file has its own smaller versions: start with the largest one that can be used.
    uint32_t level = 0;
    while (level + 1 < ktx.get_levels() && static_cast<int>(std::max(ktx.get_width(), ktx.get_height()) >> level) > kMaxTextureSize) ++level;
    basist::ktx2_image_level_info info{};
    if (!ktx.start_transcoding() || !ktx.get_image_level_info(info, level, 0, 0)) throw std::runtime_error("the KTX2 image is damaged");
    Image image{static_cast<int>(info.m_orig_width), static_cast<int>(info.m_orig_height), {}};
    image.rgba.resize(size_t(info.m_orig_width) * info.m_orig_height * 4);
    if (image.rgba.empty() || !ktx.transcode_image_level(level, 0, 0, image.rgba.data(), info.m_orig_width * info.m_orig_height, basist::transcoder_texture_format::cTFRGBA32)) {
        throw std::runtime_error("the KTX2 image is damaged");
    }
    return image;
}

// ---------------------------------------------------------------------------
// meshopt
// ---------------------------------------------------------------------------

void decodeMeshopt(void* out, size_t count, size_t stride, MeshoptMode mode, MeshoptFilter filter, const uint8_t* data, size_t size) {
    // The library only asserts these.
    bool valid = mode == MeshoptMode::Attributes ? stride > 0 && stride <= 256 && stride % 4 == 0 : stride == 2 || stride == 4;
    if (mode == MeshoptMode::Triangles) valid = valid && count % 3 == 0;
    if (mode != MeshoptMode::Attributes) valid = valid && filter == MeshoptFilter::None;
    if (filter == MeshoptFilter::Octahedral || filter == MeshoptFilter::Color) valid = valid && (stride == 4 || stride == 8);
    if (filter == MeshoptFilter::Quaternion) valid = valid && stride == 8;
    if (!valid) throw std::runtime_error("the file breaks the rules for compressed geometry");
    if (count == 0) return;

    const int result = mode == MeshoptMode::Attributes ? meshopt_decodeVertexBuffer(out, count, stride, data, size)
                     : mode == MeshoptMode::Triangles  ? meshopt_decodeIndexBuffer(out, count, stride, data, size)
                                                       : meshopt_decodeIndexSequence(out, count, stride, data, size);
    if (result != 0) throw std::runtime_error("the compressed geometry is damaged");
    switch (filter) {
        case MeshoptFilter::None: break;
        case MeshoptFilter::Octahedral: meshopt_decodeFilterOct(out, count, stride); break;
        case MeshoptFilter::Quaternion: meshopt_decodeFilterQuat(out, count, stride); break;
        case MeshoptFilter::Exponential: meshopt_decodeFilterExp(out, count, stride); break;
        case MeshoptFilter::Color: meshopt_decodeFilterColor(out, count, stride); break;
    }
}

// ---------------------------------------------------------------------------
// Draco
// ---------------------------------------------------------------------------

struct DracoMesh::Data {
    std::unique_ptr<draco::Mesh> mesh;
};

DracoMesh::DracoMesh(const uint8_t* data, size_t size, size_t maxPoints) : data_(std::make_unique<Data>()) {
    draco::DecoderBuffer buffer;
    buffer.Init(reinterpret_cast<const char*>(data), size);
    draco::Decoder decoder;
    auto           result = decoder.DecodeMeshFromBuffer(&buffer);
    if (!result.ok()) throw std::runtime_error("the compressed geometry is damaged");
    data_->mesh = std::move(result).value();
    if (points() > maxPoints) throw std::runtime_error("the model has too many vertices");
}

DracoMesh::~DracoMesh() = default;

size_t DracoMesh::points() const { return data_->mesh->num_points(); }

std::vector<uint32_t> DracoMesh::indices() const {
    std::vector<uint32_t> out;
    out.reserve(size_t(data_->mesh->num_faces()) * 3);
    for (draco::FaceIndex f(0); f < data_->mesh->num_faces(); ++f) {
        for (int k = 0; k < 3; ++k) out.push_back(data_->mesh->face(f)[size_t(k)].value());
    }
    return out;
}

namespace {

template <typename T>
std::vector<uint8_t> values(const draco::PointAttribute& a, size_t points, size_t components) {
    std::vector<uint8_t> out(points * components * sizeof(T));
    std::vector<T>       value(components);
    for (size_t p = 0; p < points; ++p) {
        if (!a.ConvertValue<T>(a.mapped_index(draco::PointIndex(static_cast<uint32_t>(p))), static_cast<int8_t>(components), value.data())) {
            throw std::runtime_error("the compressed geometry is damaged");
        }
        std::memcpy(&out[p * components * sizeof(T)], value.data(), components * sizeof(T));
    }
    return out;
}

}  // namespace

std::vector<uint8_t> DracoMesh::attribute(uint32_t id, Type type, size_t components) const {
    const draco::PointAttribute* a = data_->mesh->GetAttributeByUniqueId(id);
    if (!a || components == 0 || components > 4) throw std::runtime_error("the compressed geometry does not match its description");
    switch (type) {
        case Type::Int8: return values<int8_t>(*a, points(), components);
        case Type::Uint8: return values<uint8_t>(*a, points(), components);
        case Type::Int16: return values<int16_t>(*a, points(), components);
        case Type::Uint16: return values<uint16_t>(*a, points(), components);
        case Type::Uint32: return values<uint32_t>(*a, points(), components);
        case Type::Float: break;
    }
    return values<float>(*a, points(), components);
}

}  // namespace compression
