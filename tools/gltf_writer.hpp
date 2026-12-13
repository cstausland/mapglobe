// A small glTF 2.0 writer for the models of the tests and the demo (globe_models reads
// them), so that no model file need be kept with the code. Meshes of float positions,
// normals, texture coordinates and colours with uint32 indices; a node tree with
// translation, rotation and scale; materials with a base colour, its texture (PNG bytes),
// alpha, double-sided, emissive and unlit. As a .glb, or as .gltf JSON with its buffer in a
// data URI or a file beside it. Without Qt.

#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <string>
#include <vector>

namespace mapglobe::gltf_writer {

struct Mesh {
    std::vector<float> positions; // x, y, z each
    std::vector<float> normals;   // empty: none (the reader makes flat ones)
    std::vector<float> texcoords; // u, v each; empty: none
    std::vector<float> colours;   // r, g, b, a each; empty: none
    std::vector<std::uint32_t> indices;
    int material = -1; // none: glTF's default material
};

struct Node {
    std::string name;
    int mesh = -1;
    std::vector<int> children;
    std::array<double, 3> translation = {0.0, 0.0, 0.0};
    std::array<double, 4> rotation = {0.0, 0.0, 0.0, 1.0}; // x, y, z, w
    std::array<double, 3> scale = {1.0, 1.0, 1.0};
};

struct Material {
    std::array<double, 4> base_colour = {1.0, 1.0, 1.0, 1.0};
    int image = -1;   // its base colour texture's (Model::images)
    int wrap = 10497; // the texture's sampler, both ways (glTF's numbers)
    std::string alpha_mode = "OPAQUE";
    double alpha_cutoff = 0.5;
    bool double_sided = false;
    std::array<double, 3> emissive = {0.0, 0.0, 0.0};
    bool unlit = false;
};

struct Model {
    std::vector<Mesh> meshes;
    std::vector<Node> nodes;
    std::vector<int> roots;
    std::vector<Material> materials;
    std::vector<std::vector<std::uint8_t>> images; // PNG bytes
};

/// A box size x, y, z round centre, each face its own four corners (normals out, texture
/// coordinates 0 to 1 over each face, faces anticlockwise seen from outside).
inline Mesh box(const std::array<float, 3>& size, const std::array<float, 3>& centre = {0, 0, 0},
                int material = -1) {
    Mesh mesh;
    mesh.material = material;
    const float h[3] = {size[0] / 2, size[1] / 2, size[2] / 2};
    // Each face: its normal axis and sign, and two axes across it
    for (int axis = 0; axis < 3; ++axis) {
        for (const float sign : {1.0f, -1.0f}) {
            const int u = (axis + 1) % 3;
            const int v = (axis + 2) % 3;
            const auto first = static_cast<std::uint32_t>(mesh.positions.size() / 3);
            const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
            for (const auto& c : corners) {
                float p[3];
                p[axis] = sign * h[axis];
                p[u] = c[0] * h[u];
                p[v] = c[1] * h[v];
                for (int k = 0; k < 3; ++k) {
                    mesh.positions.push_back(p[k] + centre[static_cast<std::size_t>(k)]);
                    mesh.normals.push_back(k == axis ? sign : 0.0f);
                }
                mesh.texcoords.push_back(0.5f + 0.5f * c[0]);
                mesh.texcoords.push_back(0.5f - 0.5f * c[1]);
            }
            // u x v is +axis: anticlockwise seen from +axis as listed
            if (sign > 0) {
                mesh.indices.insert(mesh.indices.end(),
                                    {first, first + 1, first + 2, first, first + 2, first + 3});
            } else {
                mesh.indices.insert(mesh.indices.end(),
                                    {first, first + 2, first + 1, first, first + 3, first + 2});
            }
        }
    }
    return mesh;
}

/// A closed cylinder along +Z from 0 to length, of radius, with segments round it.
inline Mesh cylinder(float radius, float length, int segments, int material = -1) {
    Mesh mesh;
    mesh.material = material;
    const auto add = [&](float x, float y, float z, float nx, float ny, float nz, float s,
                         float t) {
        mesh.positions.insert(mesh.positions.end(), {x, y, z});
        mesh.normals.insert(mesh.normals.end(), {nx, ny, nz});
        mesh.texcoords.insert(mesh.texcoords.end(), {s, t});
        return static_cast<std::uint32_t>(mesh.positions.size() / 3 - 1);
    };
    for (int i = 0; i < segments; ++i) {
        const double a0 = 2.0 * std::numbers::pi * i / segments;
        const double a1 = 2.0 * std::numbers::pi * (i + 1) / segments;
        const auto c0 = static_cast<float>(std::cos(a0));
        const auto s0 = static_cast<float>(std::sin(a0));
        const auto c1 = static_cast<float>(std::cos(a1));
        const auto s1 = static_cast<float>(std::sin(a1));
        const float u0 = static_cast<float>(i) / segments;
        const float u1 = static_cast<float>(i + 1) / segments;
        const std::uint32_t a = add(radius * c0, radius * s0, 0, c0, s0, 0, u0, 1);
        const std::uint32_t b = add(radius * c1, radius * s1, 0, c1, s1, 0, u1, 1);
        const std::uint32_t c = add(radius * c1, radius * s1, length, c1, s1, 0, u1, 0);
        const std::uint32_t d = add(radius * c0, radius * s0, length, c0, s0, 0, u0, 0);
        mesh.indices.insert(mesh.indices.end(), {a, b, c, a, c, d});
        // The ends
        const std::uint32_t e = add(0, 0, length, 0, 0, 1, 0.5f, 0.5f);
        const std::uint32_t f = add(radius * c0, radius * s0, length, 0, 0, 1, 0, 0);
        const std::uint32_t g = add(radius * c1, radius * s1, length, 0, 0, 1, 1, 0);
        mesh.indices.insert(mesh.indices.end(), {e, f, g});
        const std::uint32_t k = add(0, 0, 0, 0, 0, -1, 0.5f, 0.5f);
        const std::uint32_t l = add(radius * c1, radius * s1, 0, 0, 0, -1, 1, 0);
        const std::uint32_t m = add(radius * c0, radius * s0, 0, 0, 0, -1, 0, 0);
        mesh.indices.insert(mesh.indices.end(), {k, l, m});
    }
    return mesh;
}

inline std::string base64(const std::vector<std::uint8_t>& bytes) {
    static const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        std::uint32_t v = static_cast<std::uint32_t>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) {
            v |= static_cast<std::uint32_t>(bytes[i + 1]) << 8;
        }
        if (i + 2 < bytes.size()) {
            v |= bytes[i + 2];
        }
        out += digits[(v >> 18) & 63];
        out += digits[(v >> 12) & 63];
        out += i + 1 < bytes.size() ? digits[(v >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? digits[v & 63] : '=';
    }
    return out;
}

/// The JSON of a .gltf and its one buffer's bytes. buffer_uri: "" for a .glb's own buffer,
/// "data" for a data URI, else the file's name beside it.
struct Gltf {
    nlohmann::json json;
    std::vector<std::uint8_t> bin;
};

inline Gltf gltf(const Model& model, const std::string& buffer_uri) {
    using nlohmann::json;
    Gltf out;
    json& j = out.json;
    j["asset"] = {{"version", "2.0"}, {"generator", "mapglobe gltf_writer"}};
    j["bufferViews"] = json::array();
    j["accessors"] = json::array();
    const auto view = [&](const void* data, std::size_t size, int target) {
        while (out.bin.size() % 4 != 0) {
            out.bin.push_back(0);
        }
        json v = {{"buffer", 0}, {"byteOffset", out.bin.size()}, {"byteLength", size}};
        if (target != 0) {
            v["target"] = target;
        }
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        out.bin.insert(out.bin.end(), bytes, bytes + size);
        j["bufferViews"].push_back(v);
        return static_cast<int>(j["bufferViews"].size()) - 1;
    };
    const auto floats = [&](const std::vector<float>& values, int components, const char* type,
                            bool bounds) {
        json a = {{"bufferView", view(values.data(), values.size() * 4, 34962)},
                  {"componentType", 5126},
                  {"count", values.size() / static_cast<std::size_t>(components)},
                  {"type", type}};
        if (bounds) {
            std::vector<float> low(static_cast<std::size_t>(components), 1e30f);
            std::vector<float> high(static_cast<std::size_t>(components), -1e30f);
            for (std::size_t i = 0; i < values.size(); ++i) {
                const std::size_t k = i % static_cast<std::size_t>(components);
                low[k] = std::min(low[k], values[i]);
                high[k] = std::max(high[k], values[i]);
            }
            a["min"] = low;
            a["max"] = high;
        }
        j["accessors"].push_back(a);
        return static_cast<int>(j["accessors"].size()) - 1;
    };
    j["meshes"] = json::array();
    for (const Mesh& mesh : model.meshes) {
        json attributes = {{"POSITION", floats(mesh.positions, 3, "VEC3", true)}};
        if (!mesh.normals.empty()) {
            attributes["NORMAL"] = floats(mesh.normals, 3, "VEC3", false);
        }
        if (!mesh.texcoords.empty()) {
            attributes["TEXCOORD_0"] = floats(mesh.texcoords, 2, "VEC2", false);
        }
        if (!mesh.colours.empty()) {
            attributes["COLOR_0"] = floats(mesh.colours, 4, "VEC4", false);
        }
        json indices = {{"bufferView", view(mesh.indices.data(), mesh.indices.size() * 4, 34963)},
                        {"componentType", 5125},
                        {"count", mesh.indices.size()},
                        {"type", "SCALAR"}};
        j["accessors"].push_back(indices);
        json primitive = {{"attributes", attributes},
                          {"indices", static_cast<int>(j["accessors"].size()) - 1},
                          {"mode", 4}};
        if (mesh.material >= 0) {
            primitive["material"] = mesh.material;
        }
        j["meshes"].push_back({{"primitives", json::array({primitive})}});
    }
    bool unlit = false;
    if (!model.materials.empty()) {
        j["materials"] = json::array();
        j["textures"] = json::array();
        j["samplers"] = json::array();
        for (const Material& m : model.materials) {
            json pbr = {{"baseColorFactor", m.base_colour}, {"metallicFactor", 0.0}};
            if (m.image >= 0) {
                j["samplers"].push_back({{"wrapS", m.wrap}, {"wrapT", m.wrap}});
                j["textures"].push_back(
                    {{"source", m.image}, {"sampler", static_cast<int>(j["samplers"].size()) - 1}});
                pbr["baseColorTexture"] = {{"index", static_cast<int>(j["textures"].size()) - 1}};
            }
            json material = {{"pbrMetallicRoughness", pbr},
                             {"alphaMode", m.alpha_mode},
                             {"doubleSided", m.double_sided},
                             {"emissiveFactor", m.emissive}};
            if (m.alpha_mode == "MASK") {
                material["alphaCutoff"] = m.alpha_cutoff;
            }
            if (m.unlit) {
                material["extensions"] = {{"KHR_materials_unlit", json::object()}};
                unlit = true;
            }
            j["materials"].push_back(material);
        }
        if (j["textures"].empty()) {
            j.erase("textures");
            j.erase("samplers");
        }
    }
    if (unlit) {
        j["extensionsUsed"] = json::array({"KHR_materials_unlit"});
    }
    if (!model.images.empty()) {
        j["images"] = json::array();
        for (const auto& png : model.images) {
            j["images"].push_back(
                {{"bufferView", view(png.data(), png.size(), 0)}, {"mimeType", "image/png"}});
        }
    }
    j["nodes"] = json::array();
    for (const Node& node : model.nodes) {
        json n = json::object();
        if (!node.name.empty()) {
            n["name"] = node.name;
        }
        if (node.mesh >= 0) {
            n["mesh"] = node.mesh;
        }
        if (!node.children.empty()) {
            n["children"] = node.children;
        }
        if (node.translation != std::array<double, 3>{0.0, 0.0, 0.0}) {
            n["translation"] = node.translation;
        }
        if (node.rotation != std::array<double, 4>{0.0, 0.0, 0.0, 1.0}) {
            n["rotation"] = node.rotation;
        }
        if (node.scale != std::array<double, 3>{1.0, 1.0, 1.0}) {
            n["scale"] = node.scale;
        }
        j["nodes"].push_back(n);
    }
    j["scenes"] = json::array({{{"nodes", model.roots}}});
    j["scene"] = 0;
    while (out.bin.size() % 4 != 0) {
        out.bin.push_back(0);
    }
    json buffer = {{"byteLength", out.bin.size()}};
    if (buffer_uri == "data") {
        buffer["uri"] = "data:application/octet-stream;base64," + base64(out.bin);
    } else if (!buffer_uri.empty()) {
        buffer["uri"] = buffer_uri;
    }
    j["buffers"] = json::array({buffer});
    return out;
}

/// The model as a .glb file's bytes.
inline std::vector<std::uint8_t> glb(const Model& model) {
    const Gltf made = gltf(model, "");
    std::string text = made.json.dump();
    while (text.size() % 4 != 0) {
        text += ' ';
    }
    std::vector<std::uint8_t> out;
    const auto put = [&](std::uint32_t v) {
        for (int k = 0; k < 4; ++k) {
            out.push_back(static_cast<std::uint8_t>((v >> (8 * k)) & 0xff));
        }
    };
    const auto total = static_cast<std::uint32_t>(12 + 8 + text.size() + 8 + made.bin.size());
    put(0x46546C67u); // "glTF"
    put(2);
    put(total);
    put(static_cast<std::uint32_t>(text.size()));
    put(0x4E4F534Au); // "JSON"
    out.insert(out.end(), text.begin(), text.end());
    put(static_cast<std::uint32_t>(made.bin.size()));
    put(0x004E4942u); // "BIN"
    out.insert(out.end(), made.bin.begin(), made.bin.end());
    return out;
}

} // namespace mapglobe::gltf_writer
