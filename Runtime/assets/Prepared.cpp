#include "assets/Prepared.h"

#include "assets/Compression.h"
#include "assets/Files.h"
#include "assets/ModelImporter.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <meshoptimizer.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace prepared {
namespace {

constexpr char     kMagic[8] = {'O', 'r', 'y', 'n', 'P', 'r', 'e', 'p'};
constexpr uint32_t kVersion  = 3;  // increase it with any change here, or of the structures that are written as they are

enum class Kind : uint32_t { Image, Model };
enum class Packing : uint32_t { None, Vertices, Triangles };

[[noreturn]] void damaged() { throw std::runtime_error("the prepared file is damaged"); }

class Writer {
public:
    std::vector<uint8_t> out;

    void bytes(const void* data, size_t size) {
        const auto* p = static_cast<const uint8_t*>(data);
        out.insert(out.end(), p, p + size);
    }
    template <typename T> requires std::is_trivially_copyable_v<T> void value(const T& v) { bytes(&v, sizeof(T)); }
    void text(const std::string& s) {
        value(static_cast<uint64_t>(s.size()));
        bytes(s.data(), s.size());
    }
    // `stride`: bytes that belong together, if that is not one item. Similar ones after another get much smaller.
    template <typename T> requires std::is_trivially_copyable_v<T> void array(const std::vector<T>& v, size_t stride = sizeof(T), bool triangles = false) {
        const size_t         size = v.size() * sizeof(T);
        std::vector<uint8_t> packed;
        Packing              packing = Packing::None;
        if (triangles && v.size() >= 3 && v.size() % 3 == 0) {
            if constexpr (std::is_same_v<T, uint32_t>) {
                packed.resize(meshopt_encodeIndexBufferBound(v.size(), *std::max_element(v.begin(), v.end()) + size_t(1)));
                packed.resize(meshopt_encodeIndexBuffer(packed.data(), packed.size(), v.data(), v.size()));
                packing = Packing::Triangles;
            }
        } else if (size >= 256 && stride % 4 == 0 && stride <= 256 && size % stride == 0) {
            packed.resize(meshopt_encodeVertexBufferBound(size / stride, stride));
            packed.resize(meshopt_encodeVertexBuffer(packed.data(), packed.size(), v.data(), size / stride, stride));
            packing = Packing::Vertices;
        }
        if (packed.empty() || packed.size() >= size) packing = Packing::None;
        value(static_cast<uint64_t>(v.size()));
        value(packing);
        value(static_cast<uint32_t>(stride));
        const size_t stored = packing == Packing::None ? size : packed.size();
        value(static_cast<uint64_t>(stored));
        bytes(packing == Packing::None ? static_cast<const void*>(v.data()) : packed.data(), stored);
    }
    void texts(const std::vector<std::string>& v) {
        value(static_cast<uint64_t>(v.size()));
        for (const std::string& s : v) text(s);
    }
};

class Reader {
public:
    explicit Reader(const std::vector<uint8_t>& data) : begin_(data.data()), at_(data.data()), left_(data.size()) {}

    size_t position() const { return static_cast<size_t>(at_ - begin_); }

    const uint8_t* take(size_t size) {
        if (size > left_) damaged();
        const uint8_t* p = at_;
        at_ += size;
        left_ -= size;
        return p;
    }
    template <typename T> requires std::is_trivially_copyable_v<T> void value(T& v) { std::memcpy(&v, take(sizeof(T)), sizeof(T)); }
    template <typename T> T get() {
        T v{};
        value(v);
        return v;
    }
    // Of things that take at least so many bytes each, so that a wrong number cannot fill the memory.
    size_t count(size_t each) {
        const uint64_t n = get<uint64_t>();
        if (n > left_ / std::max<size_t>(each, 1)) damaged();
        return static_cast<size_t>(n);
    }
    void text(std::string& s) {
        const size_t n = count(1);
        const auto*  p = take(n);
        s.assign(p, p + n);
    }
    template <typename T> requires std::is_trivially_copyable_v<T> void array(std::vector<T>& v) {
        const uint64_t items   = get<uint64_t>();
        const Packing  packing = get<Packing>();
        const size_t   stride  = get<uint32_t>();
        const size_t   stored  = count(1);
        const uint8_t* data    = take(stored);
        if (packing == Packing::None) {
            if (items > stored / sizeof(T) || items * sizeof(T) != stored) damaged();
        } else if (items > (uint64_t(1) << 31) / sizeof(T)) damaged();
        const size_t size = static_cast<size_t>(items) * sizeof(T);
        v.resize(static_cast<size_t>(items));
        if (packing == Packing::None) {
            if (size) std::memcpy(v.data(), data, size);
        } else if (packing == Packing::Vertices) {
            if (stride == 0 || size % stride != 0) damaged();
            compression::decodeMeshopt(v.data(), size / stride, stride, compression::MeshoptMode::Attributes, compression::MeshoptFilter::None, data, stored);
        } else if (packing == Packing::Triangles && sizeof(T) == 4) {
            compression::decodeMeshopt(v.data(), v.size(), 4, compression::MeshoptMode::Triangles, compression::MeshoptFilter::None, data, stored);
        } else damaged();
    }
    void texts(std::vector<std::string>& v) {
        v.resize(count(8));
        for (std::string& s : v) text(s);
    }

private:
    const uint8_t* begin_;
    const uint8_t* at_;
    size_t         left_;
};

// ---- The same functions describe reading and writing, so that they cannot differ ----

template <typename A> constexpr bool kReads = std::is_same_v<A, Reader>;

template <typename A, typename T> void field(A& a, T& v) {
    if constexpr (std::is_same_v<std::remove_const_t<T>, std::string>) a.text(v);
    else a.value(v);
}
template <typename A, typename... T> void fields(A& a, T&... v) { (field(a, v), ...); }

template <typename A, typename T, typename F> void list(A& a, std::vector<T>& v, size_t smallest, F&& each) {
    if constexpr (kReads<A>) v.resize(a.count(smallest));
    else a.value(static_cast<uint64_t>(v.size()));
    for (T& item : v) each(item);
}

template <typename A> void image(A& a, Image& i) {
    fields(a, i.width, i.height);
    if constexpr (kReads<A>) {
        if (i.width <= 0 || i.height <= 0 || i.width > kMaxTextureSize || i.height > kMaxTextureSize) damaged();
        a.array(i.blocks);
        if (i.blocks.size() != Image::blockBytes(i.width, i.height)) damaged();
        i.blocksEnd = a.position();
    } else a.array(i.blocks, 1);
}

template <typename A> void part(A& a, MeshPart& p) { fields(a, p.firstIndex, p.indexCount, p.material); }

template <typename A> void mesh(A& a, MeshData& m) {
    if constexpr (kReads<A>) {
        a.array(m.vertices);
        a.array(m.indices);
        a.array(m.skin);
        a.array(m.morphs);
        a.array(m.lodIndices);
    } else {
        a.array(m.vertices);
        a.array(m.indices, 4, true);
        a.array(m.skin);
        a.array(m.morphs);
        a.array(m.lodIndices, 4, true);
    }
    list(a, m.parts, 12, [&](MeshPart& p) { part(a, p); });
    list(a, m.lods, 24, [&](MeshLod& l) {
        fields(a, l.firstIndex, l.indexCount);
        list(a, l.parts, 12, [&](MeshPart& p) { part(a, p); });
        if constexpr (kReads<A>) a.array(l.errors);
        else a.array(l.errors);
    });
    a.array(m.closed);
}

template <typename A> void rig(A& a, Rig& r) {
    list(a, r.nodes, 52, [&](RigNode& n) { fields(a, n.name, n.parent, n.position, n.rotation, n.scale); });
    list(a, r.joints, 84, [&](RigJoint& j) { fields(a, j.node, j.inverseBind, j.center, j.radius); });
    a.texts(r.morphs);
    a.array(r.morphDefaults);
    a.array(r.firstMorph);
    fields(a, r.toModel);

    // Most channels of a clip share their times, which should stay so.
    std::vector<std::shared_ptr<const std::vector<float>>> times;
    if constexpr (kReads<A>) {
        times.resize(a.count(24));
        for (auto& t : times) {
            auto values = std::make_shared<std::vector<float>>();
            a.array(*values);
            t = std::move(values);
        }
    } else {
        for (const AnimationClip& c : r.clips) for (const AnimationChannel& ch : *c.channels) if (std::find(times.begin(), times.end(), ch.times) == times.end()) times.push_back(ch.times);
        a.value(static_cast<uint64_t>(times.size()));
        for (const auto& t : times) a.array(*t);
    }
    list(a, r.clips, 56, [&](AnimationClip& c) {
        fields(a, c.name, c.duration, c.mover, c.start);
        if constexpr (kReads<A>) a.array(c.path);
        else a.array(c.path);
        std::vector<AnimationChannel> channels;
        if constexpr (!kReads<A>) channels = *c.channels;
        list(a, channels, 40, [&](AnimationChannel& ch) {
            fields(a, ch.node, ch.path, ch.mode);
            uint32_t index = 0;
            if constexpr (!kReads<A>) index = static_cast<uint32_t>(std::find(times.begin(), times.end(), ch.times) - times.begin());
            a.value(index);
            if constexpr (kReads<A>) {
                if (index >= times.size()) damaged();
                ch.times = times[index];
                a.array(ch.values);
            } else {
                const size_t numbers = ch.path == AnimationChannel::Path::Rotation ? 4 : ch.path == AnimationChannel::Path::Morphs ? 1 : 3;
                a.array(ch.values, numbers * 4);
            }
        });
        if constexpr (kReads<A>) c.channels = std::make_shared<const std::vector<AnimationChannel>>(std::move(channels));
    });
}

template <typename A> void textures(A& a, std::vector<ImportedTexture>& all) {
    list(a, all, 40, [&](ImportedTexture& t) {
        fields(a, t.name, t.srgb, t.sampler.wrapU, t.sampler.wrapV, t.sampler.nearest);
        image(a, t.image);
    });
}

template <typename A> void model(A& a, ImportedModel& m) {
    fields(a, m.halfExtents, m.originalSize);
    a.texts(m.notes);
    mesh(a, m.data);
    list(a, m.materials, 78, [&](Material& x) {
        fields(a, x.name, x.baseColor, x.metallic, x.roughness, x.emissive, x.normalScale, x.occlusionStrength, x.alphaMode, x.alphaCutoff, x.unlit, x.baseColorMap, x.metallicRoughnessMap,
               x.normalMap, x.occlusionMap, x.emissiveMap);
    });
    textures(a, m.textures);
    rig(a, m.rig);
}

template <typename A> void parts(A& a, ImportedParts& p) {
    a.texts(p.notes);
    list(a, p.meshes, 100, [&](ImportedParts::Mesh& m) {
        fields(a, m.name, m.center);
        model(a, m.model);
    });
    textures(a, p.textures);
}

// What the renderer and the animation rely on, and would otherwise read beyond the end of something.
void check(const Rig& r) {
    const int nodes = static_cast<int>(r.nodes.size());
    for (int i = 0; i < nodes; ++i) if (r.nodes[static_cast<size_t>(i)].parent < -1 || r.nodes[static_cast<size_t>(i)].parent >= i) damaged();
    for (const RigJoint& j : r.joints) if (j.node < 0 || j.node >= nodes) damaged();
    if (r.firstMorph.size() != r.nodes.size() || r.morphDefaults.size() != r.morphs.size()) damaged();
    for (const int m : r.firstMorph) if (m < -1 || m >= static_cast<int>(r.morphs.size())) damaged();
    for (const AnimationClip& c : r.clips) {
        if (c.mover < -1 || c.mover >= nodes) damaged();
        for (const AnimationChannel& ch : *c.channels) {
            const size_t keys = ch.times->size() * (ch.mode == AnimationChannel::Mode::Cubic ? 3 : 1);
            const size_t each = ch.path == AnimationChannel::Path::Rotation ? 4 : ch.path == AnimationChannel::Path::Morphs ? 1 : 3;
            if (ch.node < 0 || ch.node >= nodes || keys == 0 || ch.values.size() < keys * each || static_cast<uint32_t>(ch.path) > 3 || static_cast<uint32_t>(ch.mode) > 2) damaged();
            if (ch.path == AnimationChannel::Path::Morphs && r.firstMorph[static_cast<size_t>(ch.node)] < 0) damaged();
        }
    }
}

void check(const ImportedModel& m) {
    const MeshData& d         = m.data;
    const size_t    materials = std::max<size_t>(m.materials.size(), 1);
    if (d.closed.size() != 1 + d.parts.size()) damaged();
    if (d.vertices.empty() || d.indices.empty() || (!d.skin.empty() && d.skin.size() != d.vertices.size())) damaged();
    for (const auto* indices : {&d.indices, &d.lodIndices}) if (!indices->empty() && *std::max_element(indices->begin(), indices->end()) >= d.vertices.size()) damaged();
    auto parts = [&](const std::vector<MeshPart>& list, size_t size) {
        for (const MeshPart& p : list) if (p.firstIndex > size || p.indexCount > size - p.firstIndex || p.material < 0 || static_cast<size_t>(p.material) >= materials) damaged();
    };
    parts(d.parts, d.indices.size());
    if (d.lods.size() >= static_cast<size_t>(kMaxLods)) damaged();
    for (const MeshLod& l : d.lods) {
        if (l.firstIndex > d.lodIndices.size() || l.indexCount > d.lodIndices.size() - l.firstIndex) damaged();
        if (l.parts.size() != std::max<size_t>(d.parts.size(), 1) || l.errors.size() != l.parts.size()) damaged();
        parts(l.parts, d.lodIndices.size());
    }
    for (const SkinVertex& v : d.skin) {
        for (const uint16_t j : {v.joints01[0], v.joints01[1], v.joints23[0], v.joints23[1]}) if (j >= std::max<size_t>(m.rig.joints.size(), 1)) damaged();
        if (v.firstMorph > d.morphs.size() || v.morphCount > d.morphs.size() - v.firstMorph) damaged();
    }
    for (const MorphDelta& x : d.morphs) if (x.target >= m.rig.morphs.size()) damaged();
    for (const Material& x : m.materials) {
        for (const int map : {x.baseColorMap, x.metallicRoughnessMap, x.normalMap, x.occlusionMap, x.emissiveMap}) if (map < -1 || map >= static_cast<int>(m.textures.size())) damaged();
        if (x.alphaMode > AlphaMode::Blend) damaged();
    }
    for (const ImportedTexture& t : m.textures) if (t.sampler.wrapU > SamplerDesc::Mirror || t.sampler.wrapV > SamplerDesc::Mirror) damaged();
}

Writer begin(Kind kind) {
    Writer w;
    w.bytes(kMagic, sizeof(kMagic));
    w.value(kVersion);
    w.value(kind);
    return w;
}

Reader open(const std::vector<uint8_t>& data, Kind kind) {
    if (!is(data.data(), data.size())) damaged();
    Reader r(data);
    r.take(sizeof(kMagic));
    if (r.get<uint32_t>() != kVersion) throw std::runtime_error("the file was prepared by another version of the engine");
    if (r.get<Kind>() != kind) throw std::runtime_error(kind == Kind::Image ? "this is not an image" : "this is not a model");
    return r;
}

}  // namespace

bool is(const uint8_t* data, size_t size) { return size >= sizeof(kMagic) && std::memcmp(data, kMagic, sizeof(kMagic)) == 0; }

bool isFile(const std::string& path) {
    uint8_t       start[sizeof(kMagic)] = {};
    std::ifstream in(files::toPath(path), std::ios::binary);
    return in.read(reinterpret_cast<char*>(start), sizeof(start)) && is(start, sizeof(start));
}

std::vector<uint8_t> write(const Image& i) {
    Writer w    = begin(Kind::Image);
    Image  copy = i;
    image(w, copy);
    return std::move(w.out);
}

std::vector<uint8_t> write(const ImportedModel* m, const ImportedModel* clips, const ImportedParts* p) {
    Writer w = begin(Kind::Model);
    w.value(static_cast<uint32_t>(clips != nullptr));
    if (clips) {  // first, so that they can be read without the rest
        Rig copy = clips->rig;
        rig(w, copy);
        w.texts(clips->notes);
    }
    w.value(static_cast<uint32_t>(m != nullptr));
    if (m) {
        ImportedModel copy = *m;
        model(w, copy);
    }
    w.value(static_cast<uint32_t>(p != nullptr));
    if (p) {
        ImportedParts copy = *p;
        parts(w, copy);
    }
    return std::move(w.out);
}

Image readImage(const std::vector<uint8_t>& data) {
    Reader r = open(data, Kind::Image);
    Image  i;
    image(r, i);
    return i;
}

ImportedModel readClips(const std::vector<uint8_t>& data) {
    Reader        r = open(data, Kind::Model);
    ImportedModel m;
    if (!r.get<uint32_t>()) throw std::runtime_error("the file was prepared without its animations");
    rig(r, m.rig);
    r.texts(m.notes);
    check(m.rig);
    return m;
}

ImportedParts readParts(const std::vector<uint8_t>& data) {
    Reader r = open(data, Kind::Model);
    if (r.get<uint32_t>()) {
        Rig                      skipped;
        std::vector<std::string> notes;
        rig(r, skipped);
        r.texts(notes);
    }
    if (r.get<uint32_t>()) {
        ImportedModel skipped;
        model(r, skipped);
    }
    if (!r.get<uint32_t>()) throw std::runtime_error("the file was prepared without its parts");
    ImportedParts p;
    parts(r, p);
    for (ImportedParts::Mesh& m : p.meshes) {
        m.model.textures = p.textures.empty() ? std::vector<ImportedTexture>() : std::vector<ImportedTexture>(p.textures.size());  // only their number matters
        check(m.model.rig);
        check(m.model);
        m.model.textures.clear();
        m.model.prepared = true;
    }
    for (const ImportedTexture& t : p.textures) if (t.sampler.wrapU > SamplerDesc::Mirror || t.sampler.wrapV > SamplerDesc::Mirror) damaged();
    p.prepared = true;
    return p;
}

ImportedModel readModel(const std::vector<uint8_t>& data) {
    Reader        r = open(data, Kind::Model);
    ImportedModel m;
    if (r.get<uint32_t>()) {
        Rig                      skipped;
        std::vector<std::string> notes;
        rig(r, skipped);
        r.texts(notes);
    }
    if (!r.get<uint32_t>()) throw std::runtime_error("the file was prepared without its mesh");
    model(r, m);
    check(m.rig);
    check(m);
    m.prepared = true;
    return m;
}

}  // namespace prepared
