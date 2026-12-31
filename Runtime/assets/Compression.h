#pragma once

#include "assets/Image.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// Decoders for the compressed data that glTF files can contain. They throw std::runtime_error for damaged data,
// and can be used on any thread.
namespace compression {

// Basis Universal textures (ETC1S or UASTC) in KTX2 files.
bool  isKtx2(const uint8_t* data, size_t size);
Image decodeKtx2(const uint8_t* data, size_t size);
// The same with Image::blocks for the GPU instead of pixels, with the smaller sizes of the file. Empty if it doesn't have all of them.
Image ktx2Blocks(const uint8_t* data, size_t size);

// EXT_meshopt_compression and KHR_meshopt_compression: one buffer view.
enum class MeshoptMode { Attributes, Triangles, Indices };
enum class MeshoptFilter { None, Octahedral, Quaternion, Exponential, Color };
// `out` must hold count * stride bytes.
void decodeMeshopt(void* out, size_t count, size_t stride, MeshoptMode mode, MeshoptFilter filter, const uint8_t* data, size_t size);

// KHR_draco_mesh_compression: one primitive.
class DracoMesh {
public:
    enum class Type { Int8, Uint8, Int16, Uint16, Uint32, Float };

    DracoMesh(const uint8_t* data, size_t size, size_t maxPoints);
    ~DracoMesh();

    size_t                points() const;
    std::vector<uint32_t> indices() const;  // three per triangle
    // The values of an attribute for all points, tightly packed.
    std::vector<uint8_t> attribute(uint32_t id, Type type, size_t components) const;

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

}  // namespace compression
