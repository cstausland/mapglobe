#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_models.hpp>

#include <algorithm>
#include <cgltf.h>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <locale>
#include <numbers>
#include <set>
#include <sstream>
#include <stdexcept>

namespace mapglobe::globe_models {

namespace gc = globe_chunks;
namespace gd = globe_device;
namespace gdepth = globe_depth;

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double NO_LIMIT = 1e30; // an instance row's largest factor without a limit

// ----------------------------------------------------------------- reading

/// cgltf's data, freed when it goes.
struct Parsed {
    cgltf_data* data = nullptr;
    Parsed() = default;
    Parsed(const Parsed&) = delete;
    Parsed& operator=(const Parsed&) = delete;
    ~Parsed() {
        if (data != nullptr) {
            cgltf_free(data);
        }
    }
};

std::string result_text(cgltf_result result) {
    switch (result) {
    case cgltf_result_data_too_short:
        return "it is shorter than it says";
    case cgltf_result_unknown_format:
        return "it is not glTF";
    case cgltf_result_invalid_json:
        return "its JSON is not valid";
    case cgltf_result_invalid_gltf:
        return "it is not valid glTF";
    case cgltf_result_legacy_gltf:
        return "it is glTF 1.0, not 2.0";
    case cgltf_result_out_of_memory:
        return "out of memory";
    default:
        return "cgltf could not read it";
    }
}

void parse(std::span<const std::uint8_t> file, Parsed& out) {
    cgltf_options options{};
    const cgltf_result result = cgltf_parse(&options, file.data(), file.size(), &out.data);
    if (result != cgltf_result_success) {
        out.data = nullptr;
        throw std::runtime_error("the model could not be read: " + result_text(result));
    }
}

std::string folder_of(const std::string& path) {
    const std::size_t k = path.find_last_of("/\\");
    return k == std::string::npos ? std::string() : path.substr(0, k + 1);
}

bool is_data_uri(const char* uri) {
    return std::strncmp(uri, "data:", 5) == 0;
}

bool is_remote(const char* uri) {
    return std::strstr(uri, "://") != nullptr;
}

std::string decoded_uri(const char* uri) {
    std::vector<char> text(uri, uri + std::strlen(uri) + 1);
    cgltf_decode_uri(text.data());
    return text.data();
}

/// The bytes of a data URI's base64 part; nothing when it is not base64.
std::optional<std::vector<std::uint8_t>> data_uri_bytes(const char* uri) {
    const char* comma = std::strchr(uri, ',');
    if (comma == nullptr || comma - uri < 7 || std::strncmp(comma - 7, ";base64", 7) != 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out;
    std::uint32_t bits = 0;
    int count = 0;
    for (const char* c = comma + 1; *c != '\0'; ++c) {
        int v = -1;
        if (*c >= 'A' && *c <= 'Z') {
            v = *c - 'A';
        } else if (*c >= 'a' && *c <= 'z') {
            v = *c - 'a' + 26;
        } else if (*c >= '0' && *c <= '9') {
            v = *c - '0' + 52;
        } else if (*c == '+' || *c == '-') {
            v = 62;
        } else if (*c == '/' || *c == '_') {
            v = 63;
        } else if (*c == '=') {
            break;
        } else {
            continue; // white space
        }
        bits = (bits << 6) | static_cast<std::uint32_t>(v);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(static_cast<std::uint8_t>((bits >> count) & 0xff));
        }
    }
    return out;
}

/// An accessor's values as floats (normalized integers in 0..1 or -1..1, others as they
/// are; sparse ones filled in), components each.
std::vector<float> floats_of(const cgltf_accessor* accessor, std::size_t components) {
    if (accessor == nullptr || cgltf_num_components(accessor->type) != components) {
        return {};
    }
    std::vector<float> out(accessor->count * components);
    if (cgltf_accessor_unpack_floats(accessor, out.data(), out.size()) != out.size()) {
        return {};
    }
    return out;
}

const cgltf_accessor* attribute(const cgltf_primitive& primitive, cgltf_attribute_type type,
                                int index) {
    for (cgltf_size i = 0; i < primitive.attributes_count; ++i) {
        const cgltf_attribute& a = primitive.attributes[i];
        if (a.type == type && a.index == index) {
            return a.data;
        }
    }
    return nullptr;
}

int wrap_of(cgltf_wrap_mode mode) {
    switch (mode) {
    case cgltf_wrap_mode_clamp_to_edge:
        return WRAP_CLAMP;
    case cgltf_wrap_mode_mirrored_repeat:
        return WRAP_MIRROR;
    default:
        return WRAP_REPEAT;
    }
}

ModelMaterial material_of(const cgltf_data* data, const cgltf_material& m) {
    ModelMaterial out;
    const cgltf_texture_view* view = nullptr;
    if (m.has_pbr_metallic_roughness) {
        for (int k = 0; k < 4; ++k) {
            out.base_colour[k] = m.pbr_metallic_roughness.base_color_factor[k];
        }
        view = &m.pbr_metallic_roughness.base_color_texture;
    } else if (m.has_pbr_specular_glossiness) {
        for (int k = 0; k < 4; ++k) {
            out.base_colour[k] = m.pbr_specular_glossiness.diffuse_factor[k];
        }
        view = &m.pbr_specular_glossiness.diffuse_texture;
    }
    if (view != nullptr && view->texture != nullptr && view->texture->image != nullptr) {
        out.texture = static_cast<int>(cgltf_image_index(data, view->texture->image));
        out.texcoord = view->texcoord;
        if (const cgltf_sampler* sampler = view->texture->sampler) {
            out.wrap = {wrap_of(sampler->wrap_s), wrap_of(sampler->wrap_t)};
        }
    }
    // An emissive texture is not read: without it the colour would light the whole surface
    if (m.emissive_texture.texture == nullptr) {
        const double strength =
            m.has_emissive_strength ? m.emissive_strength.emissive_strength : 1.0;
        for (int k = 0; k < 3; ++k) {
            out.emissive[k] = m.emissive_factor[k] * strength;
        }
    }
    out.alpha_mode = m.alpha_mode == cgltf_alpha_mode_mask    ? ALPHA_MASK
                     : m.alpha_mode == cgltf_alpha_mode_blend ? ALPHA_BLEND
                                                              : ALPHA_OPAQUE;
    out.alpha_cutoff = m.alpha_cutoff;
    out.double_sided = m.double_sided != 0;
    out.unlit = m.unlit != 0;
    return out;
}

/// A primitive's triangles as vertex numbers (strips and fans unrolled); nothing for points
/// and lines.
std::vector<std::uint32_t> triangles_of(const cgltf_primitive& primitive, std::size_t vertices) {
    std::vector<std::uint32_t> order;
    if (primitive.indices != nullptr) {
        order.resize(primitive.indices->count);
        if (cgltf_accessor_unpack_indices(primitive.indices, order.data(), sizeof(std::uint32_t),
                                          order.size()) != order.size()) {
            return {};
        }
    } else {
        order.resize(vertices);
        for (std::size_t i = 0; i < vertices; ++i) {
            order[i] = static_cast<std::uint32_t>(i);
        }
    }
    std::vector<std::uint32_t> out;
    switch (primitive.type) {
    case cgltf_primitive_type_triangles:
        out.assign(order.begin(),
                   order.begin() + static_cast<std::ptrdiff_t>(order.size() / 3 * 3));
        break;
    case cgltf_primitive_type_triangle_strip:
        for (std::size_t i = 2; i < order.size(); ++i) {
            // Every other triangle the other way round, so all keep the first's winding
            if (i % 2 == 0) {
                out.insert(out.end(), {order[i - 2], order[i - 1], order[i]});
            } else {
                out.insert(out.end(), {order[i - 1], order[i - 2], order[i]});
            }
        }
        break;
    case cgltf_primitive_type_triangle_fan:
        for (std::size_t i = 2; i < order.size(); ++i) {
            out.insert(out.end(), {order[0], order[i - 1], order[i]});
        }
        break;
    default:
        return {};
    }
    // Vertices it does not have, and triangles with a corner twice, are left out
    std::vector<std::uint32_t> kept;
    kept.reserve(out.size());
    for (std::size_t k = 0; k + 2 < out.size(); k += 3) {
        const std::uint32_t a = out[k];
        const std::uint32_t b = out[k + 1];
        const std::uint32_t c = out[k + 2];
        if (a < vertices && b < vertices && c < vertices && a != b && b != c && a != c) {
            kept.insert(kept.end(), {a, b, c});
        }
    }
    return kept;
}

/// One primitive as drawn, or nothing when it has no triangles.
std::optional<ModelPrimitive> primitive_of(const cgltf_primitive& primitive, int material,
                                           int texcoord) {
    const std::vector<float> positions =
        floats_of(attribute(primitive, cgltf_attribute_type_position, 0), 3);
    if (positions.empty()) {
        return std::nullopt;
    }
    const std::size_t n = positions.size() / 3;
    std::vector<std::uint32_t> triangles = triangles_of(primitive, n);
    if (triangles.empty()) {
        return std::nullopt;
    }
    std::vector<float> normals = floats_of(attribute(primitive, cgltf_attribute_type_normal, 0), 3);
    std::vector<float> uv =
        floats_of(attribute(primitive, cgltf_attribute_type_texcoord, texcoord), 2);
    const cgltf_accessor* colour_accessor = attribute(primitive, cgltf_attribute_type_color, 0);
    std::vector<float> colours = floats_of(colour_accessor, 4);
    std::size_t colour_size = 4;
    if (colours.empty()) {
        colours = floats_of(colour_accessor, 3);
        colour_size = 3;
    }
    if (normals.size() != n * 3) {
        normals.clear();
    }
    if (uv.size() != n * 2) {
        uv.clear();
    }
    if (colours.size() != n * colour_size) {
        colours.clear();
    }
    // Without normals, flat ones: each triangle its own corners (glTF says so)
    std::vector<std::uint32_t> source; // the vertex each drawn vertex is
    std::vector<std::array<float, 3>> flat;
    if (normals.empty()) {
        source = triangles;
        flat.resize(source.size());
        for (std::size_t k = 0; k + 2 < source.size(); k += 3) {
            Vec3 p[3];
            for (int c = 0; c < 3; ++c) {
                const float* q = &positions[3 * source[k + c]];
                p[c] = {q[0], q[1], q[2]};
            }
            Vec3 face = cross(p[1] - p[0], p[2] - p[0]);
            const double length = norm(face);
            face = length > 0.0 ? face / length : Vec3{0.0, 1.0, 0.0};
            for (int c = 0; c < 3; ++c) {
                flat[k + c] = {static_cast<float>(face.x), static_cast<float>(face.y),
                               static_cast<float>(face.z)};
            }
        }
        for (std::size_t k = 0; k < triangles.size(); ++k) {
            triangles[k] = static_cast<std::uint32_t>(k);
        }
    } else {
        source.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            source[i] = static_cast<std::uint32_t>(i);
        }
    }
    ModelPrimitive out;
    out.material = material;
    out.indices = std::move(triangles);
    out.vertices.resize(source.size() * gd::MODEL_VERTEX_BYTES);
    out.positions.resize(source.size());
    out.low = {INF, INF, INF};
    out.high = {-INF, -INF, -INF};
    for (std::size_t v = 0; v < source.size(); ++v) {
        const std::uint32_t i = source[v];
        float f[8] = {positions[3 * i],
                      positions[3 * i + 1],
                      positions[3 * i + 2],
                      0.0f,
                      1.0f,
                      0.0f,
                      0.0f,
                      0.0f};
        if (normals.empty()) {
            f[3] = flat[v][0];
            f[4] = flat[v][1];
            f[5] = flat[v][2];
        } else {
            const double length = std::sqrt(normals[3 * i] * normals[3 * i] +
                                            normals[3 * i + 1] * normals[3 * i + 1] +
                                            normals[3 * i + 2] * normals[3 * i + 2]);
            if (length > 1e-12) {
                for (int k = 0; k < 3; ++k) {
                    f[3 + k] = static_cast<float>(normals[3 * i + k] / length);
                }
            }
        }
        if (!uv.empty()) {
            f[6] = uv[2 * i];
            f[7] = uv[2 * i + 1];
        }
        std::uint8_t rgba[4] = {255, 255, 255, 255};
        if (!colours.empty()) {
            for (std::size_t k = 0; k < colour_size; ++k) {
                const double c =
                    std::clamp(static_cast<double>(colours[colour_size * i + k]), 0.0, 1.0);
                rgba[k] = static_cast<std::uint8_t>(std::lround(c * 255.0));
            }
        }
        std::uint8_t* at = out.vertices.data() + v * gd::MODEL_VERTEX_BYTES;
        std::memcpy(at, f, sizeof f);
        std::memcpy(at + sizeof f, rgba, sizeof rgba);
        out.positions[v] = {f[0], f[1], f[2]};
        for (int k = 0; k < 3; ++k) {
            out.low[k] = std::min(out.low[k], static_cast<double>(f[k]));
            out.high[k] = std::max(out.high[k], static_cast<double>(f[k]));
        }
    }
    return out;
}

/// glTF's axes (+X left, +Y up, +Z front) of a turned frame, in its own axes (the columns
/// of the rotation).
Mat3 turned_axes(double heading, double pitch, double roll) {
    const globe_volumes::Axes a = globe_volumes::turned(heading, pitch, roll);
    // turned() counts x right, y front, z up; glTF's X is left, Y up, Z front
    const auto gltf = [](Vec3 v) {
        return Vec3{-v.x, v.z, v.y};
    };
    const Vec3 columns[3] = {gltf(-a.right), gltf(a.up), gltf(a.front)};
    Mat3 out;
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            out.m[r][c] = columns[c][r];
        }
    }
    return out;
}

Mat4 with_linear(const Mat3& linear) {
    Mat4 out = Mat4::identity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out.m[r][c] = linear.m[r][c];
        }
    }
    return out;
}

Mat4 local_transform(const ModelNode& node, const NodeMove* move) {
    Mat4 turn = Mat4::identity();
    Vec3 offset;
    if (move != nullptr) {
        turn = with_linear(turned_axes(move->heading, move->pitch, move->roll));
        offset = {move->offset[0], move->offset[1], move->offset[2]};
    }
    Mat4 out;
    if (node.matrix) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                out.m[r][c] = (*node.matrix)[static_cast<std::size_t>(c * 4 + r)];
            }
        }
        out = out * turn;
    } else {
        const double x = node.rotation[0];
        const double y = node.rotation[1];
        const double z = node.rotation[2];
        const double w = node.rotation[3];
        const double length = std::sqrt(x * x + y * y + z * z + w * w);
        Mat3 r = Mat3::identity();
        if (length > 0.0) {
            const double a = x / length;
            const double b = y / length;
            const double c = z / length;
            const double d = w / length;
            r.m[0][0] = 1 - 2 * (b * b + c * c);
            r.m[0][1] = 2 * (a * b - c * d);
            r.m[0][2] = 2 * (a * c + b * d);
            r.m[1][0] = 2 * (a * b + c * d);
            r.m[1][1] = 1 - 2 * (a * a + c * c);
            r.m[1][2] = 2 * (b * c - a * d);
            r.m[2][0] = 2 * (a * c - b * d);
            r.m[2][1] = 2 * (b * c + a * d);
            r.m[2][2] = 1 - 2 * (a * a + b * b);
        }
        Mat4 scale = Mat4::identity();
        for (int k = 0; k < 3; ++k) {
            scale.m[k][k] = node.scale[static_cast<std::size_t>(k)];
        }
        out = with_linear(r) * turn * scale;
        for (int k = 0; k < 3; ++k) {
            out.m[k][3] = node.translation[static_cast<std::size_t>(k)];
        }
    }
    for (int k = 0; k < 3; ++k) {
        out.m[k][3] += offset[k];
    }
    return out;
}

Vec3 apply(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[0][1] * p.y + m.m[0][2] * p.z + m.m[0][3],
            m.m[1][0] * p.x + m.m[1][1] * p.y + m.m[1][2] * p.z + m.m[1][3],
            m.m[2][0] * p.x + m.m[2][1] * p.y + m.m[2][2] * p.z + m.m[2][3]};
}

Mat3 linear_of(const Mat4& m) {
    Mat3 out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out.m[r][c] = m.m[r][c];
        }
    }
    return out;
}

std::array<Vec3, 8> box_corners(const std::array<double, 3>& low,
                                const std::array<double, 3>& high) {
    std::array<Vec3, 8> out;
    for (int k = 0; k < 8; ++k) {
        out[static_cast<std::size_t>(k)] = {(k & 1) ? high[0] : low[0], (k & 2) ? high[1] : low[1],
                                            (k & 4) ? high[2] : low[2]};
    }
    return out;
}

std::vector<int> drawing_nodes(const ModelAsset& asset) {
    std::vector<int> out;
    for (std::size_t i = 0; i < asset.nodes.size(); ++i) {
        if (!asset.nodes[i].primitives.empty()) {
            out.push_back(static_cast<int>(i));
        }
    }
    return out;
}

std::vector<std::uint8_t> index_bytes(const std::vector<std::uint32_t>& indices) {
    std::vector<std::uint8_t> out(indices.size() * sizeof(std::uint32_t));
    if (!out.empty()) {
        std::memcpy(out.data(), indices.data(), out.size());
    }
    return out;
}

void fail(ModelFile& entry, const std::string& why) {
    entry.state = FILE_FAILED;
    entry.error = why;
    entry.bytes.clear();
    entry.buffers.clear();
}

/// A file's model has come: its images are to be decoded.
void take_asset(ModelFile& entry, std::shared_ptr<const ModelAsset> asset) {
    entry.asset = std::move(asset);
    entry.images.assign(entry.asset->images.size(), ModelFile::Image());
    for (std::size_t i = 0; i < entry.images.size(); ++i) {
        const ModelImage& image = entry.asset->images[i];
        if (image.bytes.empty() && image.path.empty()) {
            entry.images[i].state = IMAGE_FAILED; // on the network: not read
        }
    }
    entry.state = FILE_IMAGES;
}

} // namespace

// ----------------------------------------------------------------- the file

std::vector<std::string> model_buffer_paths(std::span<const std::uint8_t> file,
                                            const std::string& path) {
    Parsed parsed;
    parse(file, parsed);
    std::vector<std::string> out;
    const std::string folder = folder_of(path);
    for (cgltf_size i = 0; i < parsed.data->buffers_count; ++i) {
        const char* uri = parsed.data->buffers[i].uri;
        if (uri == nullptr || is_data_uri(uri)) {
            continue;
        }
        if (is_remote(uri)) {
            throw std::runtime_error(std::string("a buffer on the network is not read: ") + uri);
        }
        out.push_back(folder + decoded_uri(uri));
    }
    return out;
}

ModelAsset build_model(std::span<const std::uint8_t> file, const std::string& path,
                       const std::map<std::string, std::vector<std::uint8_t>>& buffers) {
    Parsed parsed;
    parse(file, parsed);
    cgltf_data* data = parsed.data;
    const std::string folder = folder_of(path);
    static const std::set<std::string> understood = {"KHR_mesh_quantization", "KHR_materials_unlit",
                                                     "KHR_materials_emissive_strength"};
    for (cgltf_size i = 0; i < data->extensions_required_count; ++i) {
        if (!understood.contains(data->extensions_required[i])) {
            throw std::runtime_error(std::string("the model needs ") +
                                     data->extensions_required[i] + ", which is not read");
        }
    }
    // The buffers: a .glb's own, data URIs, and files beside it
    cgltf_options options{};
    for (cgltf_size i = 0; i < data->buffers_count; ++i) {
        cgltf_buffer& buffer = data->buffers[i];
        const char* uri = buffer.uri;
        if (uri == nullptr) {
            if (i != 0 || data->bin == nullptr || data->bin_size < buffer.size) {
                throw std::runtime_error("the model's binary buffer is missing or short");
            }
            buffer.data = const_cast<void*>(data->bin);
            buffer.data_free_method = cgltf_data_free_method_none;
        } else if (is_data_uri(uri)) {
            const char* comma = std::strchr(uri, ',');
            if (comma == nullptr || comma - uri < 7 || std::strncmp(comma - 7, ";base64", 7) != 0 ||
                cgltf_load_buffer_base64(&options, buffer.size, comma + 1, &buffer.data) !=
                    cgltf_result_success) {
                throw std::runtime_error("a buffer's data URI could not be read");
            }
            buffer.data_free_method = cgltf_data_free_method_memory_free;
        } else {
            const auto found = buffers.find(folder + decoded_uri(uri));
            if (found == buffers.end() || found->second.size() < buffer.size) {
                throw std::runtime_error(std::string("the buffer ") + uri +
                                         " is missing or shorter than it says");
            }
            buffer.data = const_cast<std::uint8_t*>(found->second.data());
            buffer.data_free_method = cgltf_data_free_method_none;
        }
    }
    if (cgltf_validate(data) != cgltf_result_success) {
        throw std::runtime_error("the model is not valid glTF");
    }
    ModelAsset asset;
    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        asset.materials.push_back(material_of(data, data->materials[i]));
    }
    asset.materials.emplace_back(); // the default material
    for (cgltf_size i = 0; i < data->images_count; ++i) {
        const cgltf_image& image = data->images[i];
        ModelImage out;
        if (image.buffer_view != nullptr) {
            const std::uint8_t* bytes = cgltf_buffer_view_data(image.buffer_view);
            if (bytes != nullptr) {
                out.bytes.assign(bytes, bytes + image.buffer_view->size);
            }
        } else if (image.uri != nullptr && is_data_uri(image.uri)) {
            out.bytes = data_uri_bytes(image.uri).value_or(std::vector<std::uint8_t>());
        } else if (image.uri != nullptr && !is_remote(image.uri)) {
            out.path = folder + decoded_uri(image.uri);
        }
        asset.images.push_back(std::move(out));
    }
    // The meshes' primitives, each made once however many nodes draw it
    std::vector<std::vector<int>> mesh_primitives(data->meshes_count);
    for (cgltf_size m = 0; m < data->meshes_count; ++m) {
        const cgltf_mesh& mesh = data->meshes[m];
        for (cgltf_size p = 0; p < mesh.primitives_count; ++p) {
            const cgltf_primitive& primitive = mesh.primitives[p];
            const int material =
                primitive.material != nullptr
                    ? static_cast<int>(cgltf_material_index(data, primitive.material))
                    : static_cast<int>(asset.materials.size()) - 1;
            const int texcoord = asset.materials[static_cast<std::size_t>(material)].texcoord;
            if (std::optional<ModelPrimitive> made = primitive_of(primitive, material, texcoord)) {
                mesh_primitives[m].push_back(static_cast<int>(asset.primitives.size()));
                asset.primitives.push_back(std::move(*made));
            }
        }
    }
    // The node tree of the default scene (or the first, or every root), parents first
    std::vector<const cgltf_node*> roots;
    const cgltf_scene* scene = data->scene != nullptr
                                   ? data->scene
                                   : (data->scenes_count > 0 ? &data->scenes[0] : nullptr);
    if (scene != nullptr) {
        roots.assign(scene->nodes, scene->nodes + scene->nodes_count);
    } else {
        for (cgltf_size i = 0; i < data->nodes_count; ++i) {
            if (data->nodes[i].parent == nullptr) {
                roots.push_back(&data->nodes[i]);
            }
        }
    }
    std::vector<bool> seen(data->nodes_count, false);
    const std::function<void(const cgltf_node*, int)> visit = [&](const cgltf_node* n, int parent) {
        const cgltf_size index = cgltf_node_index(data, n);
        if (seen[index]) {
            return;
        }
        seen[index] = true;
        ModelNode node;
        node.name = n->name != nullptr ? n->name : "";
        node.index = static_cast<int>(index);
        node.parent = parent;
        if (n->has_matrix) {
            std::array<double, 16> m{};
            for (int k = 0; k < 16; ++k) {
                m[static_cast<std::size_t>(k)] = n->matrix[k];
            }
            node.matrix = m;
        } else {
            if (n->has_translation) {
                node.translation = {n->translation[0], n->translation[1], n->translation[2]};
            }
            if (n->has_rotation) {
                node.rotation = {n->rotation[0], n->rotation[1], n->rotation[2], n->rotation[3]};
            }
            if (n->has_scale) {
                node.scale = {n->scale[0], n->scale[1], n->scale[2]};
            }
        }
        if (n->mesh != nullptr) {
            node.primitives = mesh_primitives[cgltf_mesh_index(data, n->mesh)];
        }
        const int self = static_cast<int>(asset.nodes.size());
        asset.nodes.push_back(std::move(node));
        for (cgltf_size c = 0; c < n->children_count; ++c) {
            visit(n->children[c], self);
        }
    };
    for (const cgltf_node* root : roots) {
        visit(root, -1);
    }
    for (const ModelNode& node : asset.nodes) {
        for (int p : node.primitives) {
            asset.triangle_count +=
                asset.primitives[static_cast<std::size_t>(p)].indices.size() / 3;
        }
    }
    if (asset.triangle_count == 0) {
        throw std::runtime_error("the model has no triangles to draw");
    }
    return asset;
}

// ----------------------------------------------------------------- placing

std::vector<Mat4> node_transforms(const ModelAsset& asset, const NodeMoves& moves) {
    std::vector<Mat4> out(asset.nodes.size());
    for (std::size_t i = 0; i < asset.nodes.size(); ++i) {
        const ModelNode& node = asset.nodes[i];
        const auto move = node.name.empty() ? moves.end() : moves.find(node.name);
        const Mat4 local = local_transform(node, move != moves.end() ? &move->second : nullptr);
        out[i] = node.parent >= 0 ? out[static_cast<std::size_t>(node.parent)] * local : local;
    }
    return out;
}

std::array<Vec3, 2> model_bounds(const ModelAsset& asset, std::span<const Mat4> transforms) {
    Vec3 low = {INF, INF, INF};
    Vec3 high = {-INF, -INF, -INF};
    for (std::size_t i = 0; i < asset.nodes.size(); ++i) {
        for (int p : asset.nodes[i].primitives) {
            const ModelPrimitive& primitive = asset.primitives[static_cast<std::size_t>(p)];
            for (const Vec3& corner : box_corners(primitive.low, primitive.high)) {
                const Vec3 q = apply(transforms[i], corner);
                for (int k = 0; k < 3; ++k) {
                    low[k] = std::min(low[k], q[k]);
                    high[k] = std::max(high[k], q[k]);
                }
            }
        }
    }
    if (!(low.x <= high.x)) {
        return {Vec3{}, Vec3{}};
    }
    return {low, high};
}

ModelAsset sphere_model(const std::array<double, 3>& radii, const std::string& image, bool lit) {
    constexpr double PI = std::numbers::pi;
    // glTF's axes: +X left (radii[0], the right's), +Y up (radii[2]), +Z front (radii[1])
    const double a[3] = {radii[0], radii[2], radii[1]};
    ModelPrimitive p;
    const int columns = SPHERE_COLUMNS;
    const int rows = SPHERE_ROWS;
    const std::size_t count = static_cast<std::size_t>(columns + 1) * (rows + 1);
    p.vertices.resize(count * gd::MODEL_VERTEX_BYTES);
    p.positions.resize(count);
    p.low = {-a[0], -a[1], -a[2]};
    p.high = {a[0], a[1], a[2]};
    std::size_t v = 0;
    for (int j = 0; j <= rows; ++j) {
        const double t = static_cast<double>(j) / rows;
        const double lat = PI / 2.0 - PI * t;
        for (int i = 0; i <= columns; ++i) {
            // At a pole, each column's point takes the middle of its quad's longitudes
            const bool pole = j == 0 || j == rows;
            const double s = (i + (pole && i < columns ? 0.5 : 0.0)) / columns;
            const double lon = -PI + 2.0 * PI * s;
            const double unit[3] = {std::cos(lat) * std::sin(lon), std::sin(lat),
                                    std::cos(lat) * std::cos(lon)};
            float f[8];
            double normal[3];
            double length = 0.0;
            for (int k = 0; k < 3; ++k) {
                const double q = a[k] * unit[k];
                f[k] = static_cast<float>(q);
                normal[k] = q / (a[k] * a[k]);
                length += normal[k] * normal[k];
            }
            length = std::sqrt(length);
            for (int k = 0; k < 3; ++k) {
                f[3 + k] = static_cast<float>(normal[k] / length);
            }
            f[6] = static_cast<float>(s);
            f[7] = static_cast<float>(t);
            const std::uint8_t white[4] = {255, 255, 255, 255};
            std::uint8_t* at = p.vertices.data() + v * gd::MODEL_VERTEX_BYTES;
            std::memcpy(at, f, sizeof f);
            std::memcpy(at + sizeof f, white, sizeof white);
            p.positions[v] = {f[0], f[1], f[2]};
            ++v;
        }
    }
    // Anticlockwise seen from outside; the quads at the poles are triangles, with the pole's
    // point of their column
    const auto index = [](int i, int j) {
        return static_cast<std::uint32_t>(j * (SPHERE_COLUMNS + 1) + i);
    };
    for (int j = 0; j < rows; ++j) {
        for (int i = 0; i < columns; ++i) {
            if (j == 0) {
                p.indices.insert(p.indices.end(), {index(i, 0), index(i, 1), index(i + 1, 1)});
            } else if (j == rows - 1) {
                p.indices.insert(p.indices.end(), {index(i, j), index(i, rows), index(i + 1, j)});
            } else {
                p.indices.insert(p.indices.end(),
                                 {index(i, j), index(i + 1, j + 1), index(i + 1, j), index(i, j),
                                  index(i, j + 1), index(i + 1, j + 1)});
            }
        }
    }
    ModelAsset out;
    ModelNode node;
    node.name = "sphere";
    node.primitives = {0};
    out.nodes = {node};
    out.triangle_count = p.indices.size() / 3;
    out.primitives.push_back(std::move(p));
    ModelMaterial material;
    material.texture = 0;
    material.wrap = {WRAP_REPEAT, WRAP_CLAMP};
    material.unlit = !lit;
    out.materials = {material, ModelMaterial()};
    ModelImage picture;
    picture.path = image;
    out.images = {picture};
    return out;
}

std::string sphere_model_key(const std::array<double, 3>& radii, const std::string& image,
                             bool lit) {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key.precision(17);
    key << "sphere\n"
        << radii[0] << ' ' << radii[1] << ' ' << radii[2] << (lit ? "" : " unlit") << '\n'
        << image;
    return key.str();
}

Mat3 model_axes(const globe_volumes::Frame& frame, double scale) {
    const Vec3 columns[3] = {-frame.right * scale, frame.up * scale, frame.front * scale};
    Mat3 out;
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            out.m[r][c] = columns[c][r];
        }
    }
    return out;
}

double size_factor(double radius, double distance, double minimum_pixels, double largest,
                   double tan_half_fov, double height) {
    double factor = 1.0;
    if (minimum_pixels > 0.0 && radius > 0.0 && tan_half_fov > 0.0) {
        // Its diameter in pixels at factor 1: 2 r over the 2 d tan(fov / 2) / height a pixel spans
        const double pixels = radius * height / (std::max(distance, 1e-3) * tan_half_fov);
        if (pixels < minimum_pixels) {
            factor = minimum_pixels / pixels;
        }
    }
    return std::min(factor, largest);
}

void material_row(gd::Row& row, const ModelMaterial& material, bool textured) {
    for (int k = 0; k < 4; ++k) {
        row[static_cast<std::size_t>(32 + k)] = material.base_colour[static_cast<std::size_t>(k)];
    }
    row[36] = material.alpha_mode;
    row[37] = material.alpha_cutoff;
    row[38] = material.double_sided ? 1.0 : 0.0;
    row[39] = material.unlit ? 1.0 : 0.0;
    for (int k = 0; k < 3; ++k) {
        row[static_cast<std::size_t>(56 + k)] = material.emissive[static_cast<std::size_t>(k)];
    }
    row[59] = textured ? 1.0 : 0.0;
    row[60] = material.wrap[0];
    row[61] = material.wrap[1];
}

// ----------------------------------------------------------------- a copy

ModelPart::ModelPart(gc::SetId id, std::string path_, const globe_volumes::Frame& frame,
                     double height_, double scale_, double minimum_pixel_size_,
                     double maximum_scale_, const gd::Rgba& tint_, NodeMoves moves_)
    : gc::ChunkedSet(std::move(id)), path(std::move(path_)), origin(frame.origin),
      axes(model_axes(frame, scale_)), height(height_), scale(scale_),
      minimum_pixel_size(minimum_pixel_size_), maximum_scale(maximum_scale_), tint(tint_),
      moves(std::move(moves_)) {
    low = height;
    high = height;
    finish();
}

double ModelPart::largest_factor() const {
    return maximum_scale > 0.0 ? maximum_scale / scale : INF;
}

void ModelPart::place(std::shared_ptr<const ModelAsset> model) {
    asset = std::move(model);
    transforms = node_transforms(*asset, moves);
    bounds = model_bounds(*asset, transforms);
    radius = 0.0;
    for (const Vec3& corner : box_corners({bounds[0].x, bounds[0].y, bounds[0].z},
                                          {bounds[1].x, bounds[1].y, bounds[1].z})) {
        radius = std::max(radius, norm(axes * corner));
    }
    drawing = drawing_nodes(*asset);
    make_rows();
}

void ModelPart::move_to(const globe_volumes::Frame& frame, double height_) {
    origin = frame.origin;
    axes = model_axes(frame, scale);
    height = height_;
    ++poses;
    if (asset) {
        make_rows(); // the radius stays: the axes turn and scale as before
    }
}

void ModelPart::make_rows() {
    rows.assign(drawing.size() * gd::MODEL_INSTANCE_FLOATS, 0.0f);
    const gc::HighLow hl = gc::split_high_low(std::span<const Vec3>(&origin, 1));
    const double largest = largest_factor();
    for (std::size_t n = 0; n < drawing.size(); ++n) {
        const Mat4& g = transforms[static_cast<std::size_t>(drawing[n])];
        const Mat3 m = axes * linear_of(g);
        const Vec3 t = axes * Vec3{g.m[0][3], g.m[1][3], g.m[2][3]};
        float* row = rows.data() + n * gd::MODEL_INSTANCE_FLOATS;
        for (int k = 0; k < 3; ++k) {
            row[k] = hl.high[0][static_cast<std::size_t>(k)];
            row[3 + k] = hl.low[0][static_cast<std::size_t>(k)];
            for (int c = 0; c < 3; ++c) {
                row[6 + 3 * c + k] = static_cast<float>(m.m[k][c]); // column by column
            }
            row[15 + k] = static_cast<float>(t[k]);
        }
        row[18] = static_cast<float>(radius);
        row[19] = static_cast<float>(minimum_pixel_size);
        row[20] = static_cast<float>(std::isfinite(largest) ? largest : NO_LIMIT);
        for (int k = 0; k < 4; ++k) {
            row[21 + k] = static_cast<float>(tint[static_cast<std::size_t>(k)]);
        }
    }
    factor = -1.0; // sized again
}

void ModelPart::resize(double size) {
    if (size == factor && !chunks.empty()) {
        return;
    }
    factor = size;
    std::vector<Vec3> points;
    for (const Vec3& corner : box_corners({bounds[0].x, bounds[0].y, bounds[0].z},
                                          {bounds[1].x, bounds[1].y, bounds[1].z})) {
        points.push_back(origin + (axes * corner) * size);
    }
    chunks.clear();
    chunks.push_back(std::make_unique<gc::Chunk>(points, std::vector<float>(), 0));
    low = height - radius * size;
    high = height + radius * size;
    finish();
}

// ----------------------------------------------------------------- the sets

void ModelSets::add(std::shared_ptr<gc::ChunkedSet> chunk_set) {
    const auto& part = static_cast<const ModelPart&>(*chunk_set);
    std::shared_ptr<ModelFile>& entry = files[part.path];
    if (!entry) {
        entry = std::make_shared<ModelFile>();
        entry->path = part.path;
    } else if (entry->state == FILE_FAILED) {
        entry->state = FILE_NEW;
    }
    if (part.made && entry->state == FILE_NEW) {
        take_asset(*entry, part.made); // made here: only its images are read
    }
    ChunkedSets::add(std::move(chunk_set));
}

const ModelFile* ModelSets::file(const std::string& path) const {
    const auto it = files.find(path);
    return it == files.end() ? nullptr : it->second.get();
}

bool ModelSets::owns(gd::RequestId request_id) const {
    return requests.contains(request_id);
}

std::shared_ptr<const ModelAsset> ModelAssets::find(const std::string& path) const {
    const auto it = by_path_.find(path);
    return it != by_path_.end() ? it->second.asset.lock() : nullptr;
}

long long ModelAssets::begin(const std::string& path, Waiter waiter) {
    std::erase_if(by_path_, [](const auto& item) {
        return item.second.asset.expired() && item.second.reading == 0;
    });
    Entry& entry = by_path_[path];
    if (entry.reading != 0) {
        entry.waiting.push_back(std::move(waiter));
        return 0;
    }
    entry.reading = next_reading_++;
    return entry.reading;
}

void ModelAssets::done(const std::string& path, long long reading,
                       std::shared_ptr<const ModelAsset> asset, const std::string& error) {
    const auto it = by_path_.find(path);
    if (it == by_path_.end() || reading == 0 || it->second.reading != reading) {
        return;
    }
    it->second.reading = 0;
    if (asset) {
        it->second.asset = asset;
    }
    const std::vector<Waiter> waiting = std::move(it->second.waiting);
    it->second.waiting.clear();
    for (const Waiter& waiter : waiting) {
        waiter(asset, error);
    }
}

void ModelSets::start_build(const std::shared_ptr<ModelFile>& entry, gd::Host& host) {
    struct Job {
        std::vector<std::uint8_t> bytes;
        std::map<std::string, std::vector<std::uint8_t>> buffers;
        std::string path;
        std::shared_ptr<const ModelAsset> asset;
        std::string error;
    };
    entry->state = FILE_BUILDING;
    auto job = std::make_shared<Job>();
    job->bytes = std::move(entry->bytes);
    job->buffers = std::move(entry->buffers);
    job->path = entry->path;
    entry->bytes.clear();
    entry->buffers.clear();
    const std::weak_ptr<ModelFile> weak = entry;
    gd::Host* h = &host;
    const long long reading = entry->reading;
    host.work(
        [job]() {
            try {
                job->asset = std::make_shared<const ModelAsset>(
                    build_model(job->bytes, job->path, job->buffers));
            } catch (const std::exception& e) {
                job->error = e.what();
            }
            job->bytes.clear();
            job->buffers.clear();
        },
        [weak, job, h, shared = assets, reading]() {
            if (shared) {
                // The other scenes that wait for it, whether this one still wants it or not
                shared->done(job->path, reading, job->asset, job->error);
            }
            const std::shared_ptr<ModelFile> e = weak.lock();
            if (!e || e->state != FILE_BUILDING) {
                return;
            }
            if (!job->asset) {
                fail(*e, job->error);
            } else {
                take_asset(*e, job->asset);
            }
            h->request_redraw();
        });
}

void ModelSets::issue_requests(gd::Host& host) {
    for (const auto& s : sets) {
        if (!s->visible) {
            continue;
        }
        const auto it = files.find(static_cast<const ModelPart&>(*s).path);
        if (it == files.end() || it->second->state != FILE_NEW) {
            continue;
        }
        const std::shared_ptr<ModelFile> entry = it->second;
        entry->error.clear();
        entry->reading = 0;
        const std::weak_ptr<ModelFile> weak = entry;
        gd::Host* h = &host;
        if (assets) {
            // Parsed for another scene, which still shows it
            if (std::shared_ptr<const ModelAsset> asset = assets->find(entry->path)) {
                take_asset(*entry, std::move(asset));
                host.request_redraw();
                continue;
            }
            entry->reading =
                assets->begin(entry->path, [weak, h](const std::shared_ptr<const ModelAsset>& asset,
                                                     const std::string& error) {
                    const std::shared_ptr<ModelFile> e = weak.lock();
                    if (!e || e->state != FILE_READING) {
                        return;
                    }
                    if (asset) {
                        take_asset(*e, asset);
                    } else if (!error.empty()) {
                        fail(*e, error);
                    } else {
                        e->state = FILE_NEW; // the scene that read it stopped: read here
                    }
                    h->request_redraw();
                });
            if (entry->reading == 0) {
                entry->state = FILE_READING; // another scene reads it: it waits for that
                continue;
            }
        }
        entry->state = FILE_READING;
        entry->bytes.clear();
        entry->buffers.clear();
        // The scenes waiting for this reading hear when it stops before the model is made
        const auto report = [shared = assets, path = entry->path,
                             reading = entry->reading](const std::string& error) {
            if (shared) {
                shared->done(path, reading, nullptr, error);
            }
        };
        host.read_file_bytes(entry->path, [this, weak, h, report](gd::BytesAnswer answer) {
            const std::shared_ptr<ModelFile> e = weak.lock();
            if (!e || e->state != FILE_READING) {
                report("");
                return;
            }
            if (answer.result != gd::BytesAnswer::Result::bytes) {
                fail(*e, "the model file could not be read");
                report(e->error);
                h->request_redraw();
                return;
            }
            e->bytes = std::move(answer.data);
            std::vector<std::string> paths;
            try {
                paths = model_buffer_paths(e->bytes, e->path);
            } catch (const std::exception& error) {
                fail(*e, error.what());
                report(e->error);
                h->request_redraw();
                return;
            }
            const std::set<std::string> wanted(paths.begin(), paths.end());
            if (wanted.empty()) {
                start_build(e, *h);
                return;
            }
            e->buffers_wanted = wanted.size();
            for (const std::string& path : wanted) {
                h->read_file_bytes(path, [this, weak, h, path, report](gd::BytesAnswer buffer) {
                    const std::shared_ptr<ModelFile> f = weak.lock();
                    if (!f || f->state != FILE_READING) {
                        report("");
                        return;
                    }
                    if (buffer.result != gd::BytesAnswer::Result::bytes) {
                        fail(*f, "the model's buffer " + path + " could not be read");
                        report(f->error);
                        h->request_redraw();
                        return;
                    }
                    f->buffers[path] = std::move(buffer.data);
                    if (f->buffers.size() == f->buffers_wanted) {
                        start_build(f, *h);
                    }
                });
            }
        });
    }
    // The images of the files parsed
    for (auto& [path, entry] : files) {
        if (entry->state != FILE_IMAGES) {
            continue;
        }
        for (std::size_t i = 0; i < entry->images.size(); ++i) {
            ModelFile::Image& image = entry->images[i];
            if (image.state != IMAGE_NEW) {
                continue;
            }
            const ModelImage& source = entry->asset->images[i];
            const gd::RequestId request_id = next_request;
            next_request += 1;
            requests[request_id] = {path, static_cast<int>(i)};
            image.state = IMAGE_ASKED;
            if (!source.bytes.empty()) {
                if (!host.decode_image(source.bytes, request_id, 0.0)) {
                    requests.erase(request_id);
                    image.state = IMAGE_FAILED;
                }
            } else {
                host.read_image(source.path, request_id, 0.0);
            }
        }
    }
}

bool ModelSets::image_ready(gd::RequestId request_id, int width, int height,
                            std::span<const std::uint8_t> rgba) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const auto [path, index] = it->second;
    requests.erase(it);
    const auto found = files.find(path);
    if (found == files.end() || found->second->state != FILE_IMAGES ||
        index >= static_cast<int>(found->second->images.size())) {
        return false;
    }
    ModelFile::Image& image = found->second->images[static_cast<std::size_t>(index)];
    if (image.state != IMAGE_ASKED) {
        return false;
    }
    if (width <= 0 || height <= 0 ||
        rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        image.state = IMAGE_FAILED;
        return true;
    }
    image.pixels = {width, height, std::vector<std::uint8_t>(rgba.begin(), rgba.end())};
    image.state = IMAGE_DECODED;
    return true;
}

bool ModelSets::image_failed(gd::RequestId request_id) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const auto [path, index] = it->second;
    requests.erase(it);
    const auto found = files.find(path);
    if (found == files.end() || found->second->state != FILE_IMAGES ||
        index >= static_cast<int>(found->second->images.size())) {
        return false;
    }
    ModelFile::Image& image = found->second->images[static_cast<std::size_t>(index)];
    if (image.state == IMAGE_ASKED) {
        image.state = IMAGE_FAILED;
    }
    return true;
}

bool ModelSets::loading() const {
    return std::any_of(files.begin(), files.end(), [](const auto& entry) {
        const int state = entry.second->state;
        return state == FILE_READING || state == FILE_BUILDING || state == FILE_IMAGES;
    });
}

void ModelSets::upload(gd::RenderDevice& device) {
    const int max_size = device.capabilities().max_texture_size;
    for (auto& [path, entry] : files) {
        if (entry->state != FILE_IMAGES) {
            continue;
        }
        const ModelAsset& asset = *entry->asset;
        if (entry->buffers_made.size() != asset.primitives.size()) {
            entry->buffers_made.clear();
            for (const ModelPrimitive& primitive : asset.primitives) {
                entry->buffers_made.push_back(
                    {device.create_buffer(gd::BUFFER_VERTEX, primitive.vertices),
                     device.create_buffer(gd::BUFFER_INDEX32, index_bytes(primitive.indices))});
            }
        }
        bool done = true;
        for (ModelFile::Image& image : entry->images) {
            if (image.state == IMAGE_DECODED) {
                const globe_images::Pixels fitted = globe_images::fit_pixels(
                    image.pixels.width, image.pixels.height, image.pixels.rgba, max_size);
                image.texture =
                    device.create_texture(fitted.width, fitted.height, fitted.rgba, true);
                image.pixels = {};
                image.state = IMAGE_LOADED;
            }
            done = done && (image.state == IMAGE_LOADED || image.state == IMAGE_FAILED);
        }
        if (done) {
            entry->state = FILE_READY;
            entry->generation += 1;
        }
    }
}

void ModelSets::choose(const globe_camera::GlobeCamera& camera, double centre_range) {
    ChunkedSets::choose(camera, centre_range);
    const Vec3 eye = camera.eye();
    const double tan_half = camera.tan_half_fov();
    const double height = camera.view_height * camera.pixel_ratio;
    for (gc::ChunkedSet* s : shown) {
        auto& p = static_cast<ModelPart&>(*s);
        const auto it = files.find(p.path);
        if (it == files.end() || it->second->state != FILE_READY) {
            if (!p.chunks.empty()) {
                p.chunks.clear(); // not drawn until its file is ready again
                p.finish();
            }
            continue;
        }
        if (p.asset != it->second->asset) {
            p.place(it->second->asset);
        }
        p.resize(size_factor(p.radius, norm(p.origin - eye),
                             p.minimum_pixel_size * camera.pixel_ratio, p.largest_factor(),
                             tan_half, height));
    }
}

void ModelSets::prepare(gd::RenderDevice& device, const globe_camera::GlobeCamera& camera, Vec3 eye,
                        long long frame_no) {
    for (auto& [key, group] : groups) {
        group.drawn = false;
    }
    std::map<std::pair<std::string, bool>, std::vector<ModelPart*>> chosen;
    for (const gc::Culled& c : culled) {
        auto* p = static_cast<ModelPart*>(c.set);
        if (!p->asset || p->chunks.empty()) {
            continue;
        }
        p->chunks[0]->last_frame = frame_no;
        chosen[{p->path, p->translucent()}].push_back(p);
    }
    const Mat3 rotation = camera.view_rotation();
    for (auto& [key, parts] : chosen) {
        const ModelFile& entry = *files.at(key.first);
        ModelGroup& group = groups[key];
        std::vector<std::uint64_t> serials; // and how often each was given a pose
        for (const ModelPart* p : parts) {
            serials.push_back(p->serial);
            serials.push_back(p->poses);
        }
        if (serials != group.serials || group.generation != entry.generation ||
            group.buffers.empty()) {
            for (int handle : group.buffers) {
                device.destroy_buffer(handle);
            }
            group.buffers.clear();
            const std::size_t nodes = parts[0]->drawing.size();
            for (std::size_t n = 0; n < nodes; ++n) {
                std::vector<float> rows;
                rows.reserve(parts.size() * gd::MODEL_INSTANCE_FLOATS);
                for (const ModelPart* p : parts) {
                    const auto first = p->rows.begin() +
                                       static_cast<std::ptrdiff_t>(n * gd::MODEL_INSTANCE_FLOATS);
                    rows.insert(rows.end(), first, first + gd::MODEL_INSTANCE_FLOATS);
                }
                group.buffers.push_back(
                    device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(rows)));
            }
            group.serials = std::move(serials);
            group.generation = entry.generation;
            group.count = static_cast<int>(parts.size());
        }
        // Where the copies are: one sphere round them all, and the view depths they span
        std::vector<Vec3> centres;
        std::vector<double> radii;
        std::vector<double> floors;
        Vec3 low = {INF, INF, INF};
        Vec3 high = {-INF, -INF, -INF};
        for (const ModelPart* p : parts) {
            centres.push_back(p->centres[0]);
            radii.push_back(p->radii[0]);
            floors.push_back(std::max(norm(p->centres[0] - eye) - p->radii[0],
                                      gdepth::height_gap(camera.height, p->low, p->high)));
            for (int k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], p->centres[0][k] - p->radii[0]);
                high[k] = std::max(high[k], p->centres[0][k] + p->radii[0]);
            }
        }
        group.centre = (low + high) * 0.5;
        group.radius = 0.0;
        for (std::size_t i = 0; i < centres.size(); ++i) {
            group.radius = std::max(group.radius, norm(centres[i] - group.centre) + radii[i]);
        }
        const gdepth::DepthRange range =
            gdepth::view_depths(centres, radii, eye, rotation, floors, camera.cos_half_diagonal());
        group.nearest =
            *std::min_element(range.nearest.begin(), range.nearest.end()) * (1.0 - gc::DEPTH_PULL);
        group.farthest = *std::max_element(range.farthest.begin(), range.farthest.end());
        group.drawn = true;
        last_item_count += static_cast<int>(entry.asset->triangle_count) * group.count;
    }
}

void ModelSets::build_draws(const globe_camera::GlobeCamera& camera, Vec3 eye,
                            std::vector<gd::DepthSlice>& slices, double near_plane, int layer) {
    const bool translucent = layer == globe_meshes::LAYER_TRANSLUCENT;
    std::vector<std::pair<double, const std::pair<std::string, bool>*>> order;
    for (const auto& [key, group] : groups) {
        if (group.drawn) {
            order.emplace_back(norm(group.centre - eye), &key);
        }
    }
    if (translucent) {
        // Farthest first, as the translucent meshes
        std::stable_sort(order.begin(), order.end(),
                         [](const auto& a, const auto& b) { return a.first > b.first; });
    }
    gd::Row common = common_row(camera, eye, near_plane);
    common[40] = 0.0; // not pulled towards the eye
    for (const auto& [distance, key] : order) {
        const ModelGroup& group = groups.at(*key);
        const ModelFile& entry = *files.at(key->first);
        const ModelAsset& asset = *entry.asset;
        const std::vector<int> drawing = drawing_nodes(asset);
        std::vector<gd::DrawCommand> draws;
        std::vector<gd::Row> rows;
        for (std::size_t n = 0; n < drawing.size() && n < group.buffers.size(); ++n) {
            for (int p : asset.nodes[static_cast<std::size_t>(drawing[n])].primitives) {
                const ModelPrimitive& primitive = asset.primitives[static_cast<std::size_t>(p)];
                const ModelMaterial& material =
                    asset.materials[static_cast<std::size_t>(primitive.material)];
                const bool blended = key->second || material.alpha_mode == ALPHA_BLEND;
                if (blended != translucent) {
                    continue;
                }
                int texture = 0;
                if (material.texture >= 0 &&
                    material.texture < static_cast<int>(entry.images.size())) {
                    const ModelFile::Image& image =
                        entry.images[static_cast<std::size_t>(material.texture)];
                    texture = image.state == IMAGE_LOADED ? image.texture : 0;
                }
                const std::array<int, 2>& made = entry.buffers_made[static_cast<std::size_t>(p)];
                draws.push_back({blended ? gd::PIPELINE_MODEL_TRANSLUCENT : gd::PIPELINE_MODEL,
                                 made[0], made[1], static_cast<int>(primitive.indices.size()),
                                 texture, group.buffers[n], group.count});
                gd::Row row = common;
                material_row(row, material, texture != 0);
                rows.push_back(row);
            }
        }
        if (draws.empty()) {
            continue;
        }
        last_draw_count += static_cast<int>(draws.size());
        const std::vector<double> nearest(draws.size(), group.nearest);
        const std::vector<double> farthest(draws.size(), group.farthest);
        add_ranged(slices, draws, rows, nearest, farthest);
    }
}

std::vector<globe_shadows::Caster> ModelSets::shadow_casters() const {
    std::vector<globe_shadows::Caster> out;
    for (const auto& [key, group] : groups) {
        if (!group.drawn || key.second) {
            continue;
        }
        const ModelFile& entry = *files.at(key.first);
        const ModelAsset& asset = *entry.asset;
        const std::vector<int> drawing = drawing_nodes(asset);
        for (std::size_t n = 0; n < drawing.size() && n < group.buffers.size(); ++n) {
            for (int p : asset.nodes[static_cast<std::size_t>(drawing[n])].primitives) {
                const ModelPrimitive& primitive = asset.primitives[static_cast<std::size_t>(p)];
                if (asset.materials[static_cast<std::size_t>(primitive.material)].alpha_mode ==
                    ALPHA_BLEND) {
                    continue;
                }
                const std::array<int, 2>& made = entry.buffers_made[static_cast<std::size_t>(p)];
                out.push_back(
                    {{gd::PIPELINE_MODEL_SHADOW, made[0], made[1],
                      static_cast<int>(primitive.indices.size()), 0, group.buffers[n], group.count},
                     group.centre,
                     group.radius,
                     {},
                     std::nullopt,
                     std::nullopt});
            }
        }
    }
    return out;
}

void ModelSets::release_retired(gd::RenderDevice& device) {
    retired.clear();
    for (auto it = files.begin(); it != files.end();) {
        const std::string& path = it->first;
        const bool used = std::any_of(sets.begin(), sets.end(), [&](const auto& s) {
            return static_cast<const ModelPart&>(*s).path == path;
        });
        if (used) {
            ++it;
            continue;
        }
        for (const std::array<int, 2>& made : it->second->buffers_made) {
            device.destroy_buffer(made[0]);
            device.destroy_buffer(made[1]);
        }
        for (const ModelFile::Image& image : it->second->images) {
            if (image.texture != 0) {
                device.destroy_texture(image.texture);
            }
        }
        it = files.erase(it);
    }
    for (auto it = groups.begin(); it != groups.end();) {
        if (files.contains(it->first.first)) {
            ++it;
            continue;
        }
        for (int handle : it->second.buffers) {
            device.destroy_buffer(handle);
        }
        it = groups.erase(it);
    }
}

void ModelSets::gpu_lost() {
    retired.clear();
    for (auto& [path, entry] : files) {
        entry->buffers_made.clear();
        for (ModelFile::Image& image : entry->images) {
            image.texture = 0;
            if (image.state == IMAGE_LOADED) {
                image.state = IMAGE_NEW; // decoded again
            }
        }
        if (entry->state == FILE_READY) {
            entry->state = FILE_IMAGES;
        }
    }
    for (auto& [key, group] : groups) {
        group.buffers.clear();
        group.serials.clear();
    }
    corner_buffer = 0;
}

} // namespace mapglobe::globe_models
