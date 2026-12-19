// GlobeModels: glTF files read (a .glb, a
// .gltf with its buffer in a data URI or beside it, quantized attributes, strips and fans,
// flat normals, the materials), what is refused, nodes moved, a copy placed and sized, and
// the scene: the file read once for its copies, its image decoded, its draws, picking a
// node, the shadows, the minimum pixel size, and the memory given back; a sphere with an
// image, a model made here.

#include "../tools/gltf_writer.hpp"

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_volumes.hpp>

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gm = mapglobe::globe_math;
namespace gmod = mapglobe::globe_models;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gvol = mapglobe::globe_volumes;
namespace gw = mapglobe::gltf_writer;
using doctest::Approx;
using mapglobe::Mat4;
using mapglobe::Vec3;
using nlohmann::json;

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double METRES_PER_DEGREE = 111319.49; // along the equator

std::vector<std::uint8_t> bytes_of(const json& j) {
    const std::string text = j.dump();
    return {text.begin(), text.end()};
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

/// A drawn vertex's floats: position, normal, texture coordinates.
std::array<float, 8> vertex(const gmod::ModelPrimitive& p, std::size_t v) {
    std::array<float, 8> f{};
    std::memcpy(f.data(), p.vertices.data() + v * gd::MODEL_VERTEX_BYTES, sizeof f);
    return f;
}

Vec3 moved(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[0][1] * p.y + m.m[0][2] * p.z + m.m[0][3],
            m.m[1][0] * p.x + m.m[1][1] * p.y + m.m[1][2] * p.z + m.m[1][3],
            m.m[2][0] * p.x + m.m[2][1] * p.y + m.m[2][2] * p.z + m.m[2][3]};
}

/// Within tolerance of b's length (or of 1, for short ones).
void check_near(Vec3 a, Vec3 b, double tolerance = 1e-9) {
    CHECK(mapglobe::norm(a - b) <= tolerance * std::max(1.0, mapglobe::norm(b)));
}

/// One box, 2 x 4 x 6, standing on its node's origin, red at every corner, in a material
/// with an emissive colour, masked and double-sided.
gw::Model one_box() {
    gw::Model model;
    gw::Mesh mesh = gw::box({2, 4, 6}, {0, 2, 0}, 0);
    for (std::size_t i = 0; i < mesh.positions.size() / 3; ++i) {
        mesh.colours.insert(mesh.colours.end(), {1.0f, 0.0f, 0.0f, 1.0f});
    }
    model.meshes = {mesh};
    gw::Material paint;
    paint.base_colour = {0.5, 0.6, 0.7, 1.0};
    paint.emissive = {0.1, 0.2, 0.3};
    paint.alpha_mode = "MASK";
    paint.alpha_cutoff = 0.3;
    paint.double_sided = true;
    model.materials = {paint};
    gw::Node hull;
    hull.name = "hull";
    hull.mesh = 0;
    model.nodes = {hull};
    model.roots = {0};
    return model;
}

void check_box(const gmod::ModelAsset& asset) {
    REQUIRE(asset.nodes.size() == 1);
    CHECK(asset.nodes[0].name == "hull");
    CHECK(asset.nodes[0].index == 0);
    CHECK(asset.nodes[0].parent == -1);
    CHECK(asset.nodes[0].primitives == std::vector<int>{0});
    REQUIRE(asset.primitives.size() == 1);
    const gmod::ModelPrimitive& p = asset.primitives[0];
    CHECK(p.indices.size() == 36);
    CHECK(p.positions.size() == 24);
    CHECK(p.vertices.size() == 24 * gd::MODEL_VERTEX_BYTES);
    CHECK(p.low == std::array<double, 3>{-1.0, 0.0, -3.0});
    CHECK(p.high == std::array<double, 3>{1.0, 4.0, 3.0});
    CHECK(p.material == 0);
    CHECK(asset.triangle_count == 12);
    // COLOR_0 in 8 bits after the floats
    CHECK(p.vertices[32] == 255);
    CHECK(p.vertices[33] == 0);
    CHECK(p.vertices[34] == 0);
    CHECK(p.vertices[35] == 255);
    REQUIRE(asset.materials.size() == 2); // and glTF's default
    const gmod::ModelMaterial& m = asset.materials[0];
    CHECK(m.base_colour[0] == Approx(0.5));
    CHECK(m.base_colour[2] == Approx(0.7));
    CHECK(m.emissive[1] == Approx(0.2));
    CHECK(m.alpha_mode == gmod::ALPHA_MASK);
    CHECK(m.alpha_cutoff == Approx(0.3));
    CHECK(m.double_sided);
    CHECK_FALSE(m.unlit);
    CHECK(m.texture == -1);
    const gmod::ModelMaterial& fallback = asset.materials[1];
    CHECK(fallback.base_colour == std::array<double, 4>{1.0, 1.0, 1.0, 1.0});
    CHECK(fallback.alpha_mode == gmod::ALPHA_OPAQUE);
    CHECK_FALSE(fallback.double_sided);
}

/// A .gltf written by hand around a buffer in a data URI.
json handmade(const std::vector<std::uint8_t>& bin) {
    return {{"asset", {{"version", "2.0"}}},
            {"buffers",
             json::array({{{"byteLength", bin.size()},
                           {"uri", "data:application/octet-stream;base64," + gw::base64(bin)}}})},
            {"nodes", json::array({{{"mesh", 0}}})},
            {"scenes", json::array({{{"nodes", json::array({0})}}})},
            {"scene", 0}};
}

template <typename T>
void put(std::vector<std::uint8_t>& out, T value) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&value);
    out.insert(out.end(), p, p + sizeof value);
}

/// A unit square in z = 0 of four corners, drawn as mode (5: a strip, 6: a fan, 0: points).
json square(int mode) {
    std::vector<std::uint8_t> bin;
    // A strip zigzags; a fan goes round
    const float strip[] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    const float fan[] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
    for (const float p : mode == 6 ? fan : strip) {
        put(bin, p);
    }
    json j = handmade(bin);
    j["bufferViews"] = json::array({{{"buffer", 0}, {"byteLength", 48}}});
    j["accessors"] = json::array({{{"bufferView", 0},
                                   {"componentType", 5126},
                                   {"count", 4},
                                   {"type", "VEC3"},
                                   {"min", {0, 0, 0}},
                                   {"max", {1, 1, 0}}}});
    j["meshes"] = json::array(
        {{{"primitives", json::array({{{"attributes", {{"POSITION", 0}}}, {"mode", mode}}})}}});
    return j;
}

/// A vehicle: a textured body, a turret on it, a canopy seen through.
gw::Model vehicle() {
    gw::Model m;
    gw::Material paint;
    paint.base_colour = {0.8, 0.2, 0.2, 1.0};
    paint.image = 0;
    gw::Material glass;
    glass.base_colour = {0.5, 0.7, 1.0, 0.4};
    glass.alpha_mode = "BLEND";
    m.materials = {paint, glass};
    m.images = {{1, 2, 3, 4}}; // the Host decodes them
    m.meshes = {gw::box({20, 10, 40}, {0, 5, 0}, 0), gw::box({6, 4, 6}, {0, 2, 0}),
                gw::box({4, 2, 4}, {0, 1, 0}, 1)};
    gw::Node body;
    body.name = "body";
    body.mesh = 0;
    body.children = {1, 2};
    gw::Node turret;
    turret.name = "turret";
    turret.mesh = 1;
    turret.translation = {0, 10, 0};
    gw::Node canopy;
    canopy.name = "canopy";
    canopy.mesh = 2;
    canopy.translation = {0, 10, 12};
    m.nodes = {body, turret, canopy};
    m.roots = {0};
    return m;
}

/// A Host with files in memory: it answers reads and runs work when run() is called, and
/// records the images it is asked to decode or read.
class ModelHost : public gd::Host {
public:
    struct Decode {
        std::vector<std::uint8_t> bytes;
        gd::RequestId request_id;
    };
    std::map<std::string, std::vector<std::uint8_t>> files;
    std::vector<std::string> file_reads;
    std::vector<Decode> decodes;
    std::vector<std::pair<std::string, gd::RequestId>> image_reads;
    std::deque<std::function<void()>> tasks;
    double clock = 1718967600.0; // 2024-06-21 11:00 UTC: the sun high over Norway

    double wall_time() override { return clock; }
    void post(std::function<void()> task) override { tasks.push_back(std::move(task)); }
    void work(std::function<void()> job, std::function<void()> done) override {
        tasks.push_back([job = std::move(job), done = std::move(done)]() {
            job();
            done();
        });
    }
    void read_file_bytes(const std::string& path, gd::BytesCallback done) override {
        file_reads.push_back(path);
        gd::BytesAnswer answer;
        if (const auto it = files.find(path); it != files.end()) {
            answer.result = gd::BytesAnswer::Result::bytes;
            answer.data = it->second;
        }
        tasks.push_back([done = std::move(done), answer]() { done(answer); });
    }
    bool decode_image(std::vector<std::uint8_t> bytes, gd::RequestId request_id,
                      double /*max_size*/) override {
        decodes.push_back({std::move(bytes), request_id});
        return true;
    }
    void read_image(const std::string& path, gd::RequestId request_id,
                    double /*max_size*/) override {
        image_reads.emplace_back(path, request_id);
    }
    void run() {
        while (!tasks.empty()) {
            std::function<void()> task = std::move(tasks.front());
            tasks.pop_front();
            task();
        }
    }
};

struct Drawn {
    gd::DrawCommand draw;
    std::vector<float> row;
};

std::vector<Drawn> model_draws(const gd::Frame& frame) {
    std::vector<Drawn> out;
    for (const gd::DepthSlice& slice : frame.passes.back().slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            const int pipeline = slice.draws[i].pipeline;
            if (pipeline != gd::PIPELINE_MODEL && pipeline != gd::PIPELINE_MODEL_TRANSLUCENT) {
                continue;
            }
            const auto first = slice.draw_uniforms.begin() +
                               static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
            out.push_back({slice.draws[i], {first, first + gd::DRAW_UNIFORM_FLOATS}});
        }
    }
    return out;
}

int count_pipeline(const gd::RenderPass& pass, int pipeline) {
    int n = 0;
    for (const gd::DepthSlice& slice : pass.slices) {
        for (const gd::DrawCommand& d : slice.draws) {
            n += d.pipeline == pipeline ? 1 : 0;
        }
    }
    return n;
}

std::vector<float> floats_in(const gd::RecordingDevice& device, int handle) {
    const std::vector<std::uint8_t>& bytes = device.buffers.at(handle).second;
    std::vector<float> out(bytes.size() / sizeof(float));
    std::memcpy(out.data(), bytes.data(), out.size() * sizeof(float));
    return out;
}

const gmod::ModelPart* part_of(const gs::GlobeScene& scene, const std::string& owner) {
    for (const auto& s : scene.models.sets) {
        if (s->owner == owner) {
            return static_cast<const gmod::ModelPart*>(s.get());
        }
    }
    return nullptr;
}

go::ModelItem copy_at(const std::string& file, double east_metres) {
    go::ModelItem item;
    item.model = file;
    item.lon = 10.0 + east_metres / (METRES_PER_DEGREE * std::cos(60.0 * std::numbers::pi / 180.0));
    item.lat = 60.0;
    return item;
}

} // namespace

TEST_CASE("models: a .glb, and a .gltf with its buffer in a data URI or beside it") {
    const gw::Model model = one_box();
    SUBCASE("a .glb") {
        const std::vector<std::uint8_t> file = gw::glb(model);
        CHECK(gmod::model_buffer_paths(file, "dir/box.glb").empty());
        check_box(gmod::build_model(file, "dir/box.glb", {}));
    }
    SUBCASE("a data URI") {
        const std::vector<std::uint8_t> file = bytes_of(gw::gltf(model, "data").json);
        CHECK(gmod::model_buffer_paths(file, "dir/box.gltf").empty());
        check_box(gmod::build_model(file, "dir/box.gltf", {}));
    }
    SUBCASE("beside it, its URI decoded") {
        const gw::Gltf made = gw::gltf(model, "box%20data.bin");
        const std::vector<std::uint8_t> file = bytes_of(made.json);
        CHECK(gmod::model_buffer_paths(file, "dir/box.gltf") ==
              std::vector<std::string>{"dir/box data.bin"});
        CHECK(gmod::model_buffer_paths(file, "C:\\models\\box.gltf") ==
              std::vector<std::string>{"C:\\models\\box data.bin"});
        CHECK(gmod::model_buffer_paths(file, "box.gltf") ==
              std::vector<std::string>{"box data.bin"});
        check_box(gmod::build_model(file, "dir/box.gltf", {{"dir/box data.bin", made.bin}}));
        // Missing, or shorter than it says
        CHECK(contains(error_of([&] { gmod::build_model(file, "dir/box.gltf", {}); }),
                       "is missing or shorter"));
        std::vector<std::uint8_t> shorter = made.bin;
        shorter.resize(shorter.size() - 4);
        CHECK(contains(error_of([&] {
                           gmod::build_model(file, "dir/box.gltf", {{"dir/box data.bin", shorter}});
                       }),
                       "is missing or shorter"));
    }
    SUBCASE("a buffer on the network is not read") {
        json j = gw::gltf(model, "box.bin").json;
        j["buffers"][0]["uri"] = "https://example.com/box.bin";
        CHECK(contains(error_of([&] { gmod::model_buffer_paths(bytes_of(j), "dir/box.gltf"); }),
                       "on the network"));
    }
}

TEST_CASE("models: what is read from a file, and what is refused") {
    SUBCASE("flat normals where a primitive has none") {
        gw::Model model = one_box();
        model.meshes[0].normals.clear();
        const gmod::ModelAsset asset = gmod::build_model(gw::glb(model), "box.glb", {});
        const gmod::ModelPrimitive& p = asset.primitives[0];
        CHECK(p.positions.size() == 36); // each triangle its own corners
        REQUIRE(p.indices.size() == 36);
        for (std::size_t k = 0; k < 36; ++k) {
            CHECK(p.indices[k] == k);
        }
        for (std::size_t t = 0; t < 12; ++t) {
            const std::array<float, 8> a = vertex(p, 3 * t);
            const std::array<float, 8> b = vertex(p, 3 * t + 2);
            CHECK(std::abs(a[3]) + std::abs(a[4]) + std::abs(a[5]) == Approx(1.0)); // on an axis
            CHECK(a[3] == b[3]);
            CHECK(a[4] == b[4]);
            CHECK(a[5] == b[5]);
            // Outwards: the same way as the corner from the box's middle
            const double outwards = a[3] * a[0] + a[4] * (a[1] - 2.0) + a[5] * a[2];
            CHECK(outwards > 0.0);
        }
    }
    SUBCASE("strips and fans become triangles, keeping their winding") {
        for (const int mode : {5, 6}) {
            const gmod::ModelAsset asset = gmod::build_model(bytes_of(square(mode)), "s.gltf", {});
            REQUIRE(asset.primitives.size() == 1);
            CHECK(asset.triangle_count == 2);
            const gmod::ModelPrimitive& p = asset.primitives[0];
            for (std::size_t v = 0; v < p.positions.size(); ++v) {
                CHECK(vertex(p, v)[5] == Approx(1.0)); // flat normals, all +Z
            }
        }
        CHECK(contains(error_of([] { gmod::build_model(bytes_of(square(0)), "s.gltf", {}); }),
                       "no triangles"));
    }
    SUBCASE("quantized attributes (KHR_mesh_quantization)") {
        std::vector<std::uint8_t> bin;
        const std::int16_t corners[] = {0, 0, 0, 0, 100, 0, 0, 0, 0, 100, 0, 0};
        for (const std::int16_t p : corners) {
            put(bin, p); // three corners, each padded to 8 bytes
        }
        const std::int8_t normal[] = {0, 0, 127, 0};
        for (int k = 0; k < 3; ++k) {
            for (const std::int8_t n : normal) {
                put(bin, n);
            }
        }
        const std::uint8_t indices[] = {0, 1, 2, 0};
        for (const std::uint8_t i : indices) {
            put(bin, i);
        }
        json j = handmade(bin);
        j["extensionsUsed"] = json::array({"KHR_mesh_quantization"});
        j["extensionsRequired"] = json::array({"KHR_mesh_quantization"});
        j["nodes"][0]["scale"] = {0.01, 0.01, 0.01};
        j["bufferViews"] =
            json::array({{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 24}, {"byteStride", 8}},
                         {{"buffer", 0}, {"byteOffset", 24}, {"byteLength", 12}, {"byteStride", 4}},
                         {{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 3}}});
        j["accessors"] = json::array(
            {{{"bufferView", 0},
              {"componentType", 5122},
              {"count", 3},
              {"type", "VEC3"},
              {"min", {0, 0, 0}},
              {"max", {100, 100, 0}}},
             {{"bufferView", 1},
              {"componentType", 5120},
              {"normalized", true},
              {"count", 3},
              {"type", "VEC3"}},
             {{"bufferView", 2}, {"componentType", 5121}, {"count", 3}, {"type", "SCALAR"}}});
        j["meshes"] = json::array(
            {{{"primitives", json::array({{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}}},
                                           {"indices", 2}}})}}});
        const gmod::ModelAsset asset = gmod::build_model(bytes_of(j), "q.gltf", {});
        const gmod::ModelPrimitive& p = asset.primitives[0];
        REQUIRE(p.positions.size() == 3);
        CHECK(p.positions[1][0] == 100.0f);
        CHECK(p.positions[2][1] == 100.0f);
        CHECK(vertex(p, 0)[5] == Approx(1.0));
        CHECK(p.indices == std::vector<std::uint32_t>{0, 1, 2});
        const std::vector<Mat4> transforms = gmod::node_transforms(asset, {});
        const std::array<Vec3, 2> bounds = gmod::model_bounds(asset, transforms);
        check_near(bounds[1], {1.0, 1.0, 0.0}, 1e-6); // the scale in float32
    }
    SUBCASE("textures: inside the file, in a data URI, beside it; the sampler's wrapping") {
        gw::Model model = one_box();
        model.images = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 9, 9, 9}};
        model.materials[0].image = 0;
        model.materials[0].wrap = 33071; // clamp
        gw::Material mirrored;
        mirrored.image = 1;
        mirrored.wrap = 33648;
        gw::Material beside;
        beside.image = 2;
        model.materials.push_back(mirrored);
        model.materials.push_back(beside);
        json j = gw::gltf(model, "data").json;
        j["images"][1] = {{"uri", "data:image/png;base64,AQIDBA=="}};
        j["images"][2] = {{"uri", "tex%20a.png"}};
        const gmod::ModelAsset asset = gmod::build_model(bytes_of(j), "dir/box.gltf", {});
        REQUIRE(asset.images.size() == 3);
        CHECK(asset.images[0].bytes == std::vector<std::uint8_t>{1, 2, 3, 4});
        CHECK(asset.images[0].path.empty());
        CHECK(asset.images[1].bytes == std::vector<std::uint8_t>{1, 2, 3, 4});
        CHECK(asset.images[2].bytes.empty());
        CHECK(asset.images[2].path == "dir/tex a.png");
        REQUIRE(asset.materials.size() == 4);
        CHECK(asset.materials[0].texture == 0);
        CHECK(asset.materials[0].wrap == std::array<int, 2>{gmod::WRAP_CLAMP, gmod::WRAP_CLAMP});
        CHECK(asset.materials[1].texture == 1);
        CHECK(asset.materials[1].wrap == std::array<int, 2>{gmod::WRAP_MIRROR, gmod::WRAP_MIRROR});
        CHECK(asset.materials[2].wrap == std::array<int, 2>{gmod::WRAP_REPEAT, gmod::WRAP_REPEAT});
        // The texture coordinates as given
        const std::array<float, 8> first = vertex(asset.primitives[0], 0);
        CHECK(first[6] == 0.0f);
        CHECK(first[7] == 1.0f);
    }
    SUBCASE("unlit, the emissive strength, and an emissive texture left out") {
        gw::Model model = one_box();
        model.materials[0].unlit = true;
        json j = gw::gltf(model, "data").json;
        CHECK(gmod::build_model(bytes_of(j), "b.gltf", {}).materials[0].unlit);
        j["materials"][0]["extensions"]["KHR_materials_emissive_strength"] = {
            {"emissiveStrength", 4.0}};
        j["extensionsUsed"].push_back("KHR_materials_emissive_strength");
        j["extensionsRequired"] = json::array({"KHR_materials_emissive_strength"});
        CHECK(gmod::build_model(bytes_of(j), "b.gltf", {}).materials[0].emissive[2] == Approx(1.2));
        model.images = {{1, 2, 3, 4}};
        json textured = gw::gltf(model, "data").json;
        textured["textures"] = json::array({{{"source", 0}}});
        textured["materials"][0]["emissiveTexture"] = {{"index", 0}};
        const gmod::ModelMaterial m =
            gmod::build_model(bytes_of(textured), "b.gltf", {}).materials[0];
        CHECK(m.emissive == std::array<double, 3>{0.0, 0.0, 0.0});
    }
    SUBCASE("refused: not glTF, not valid, an extension it needs") {
        const std::vector<std::uint8_t> text = {'h', 'e', 'l', 'l', 'o'};
        CHECK(contains(error_of([&] { gmod::build_model(text, "x.gltf", {}); }),
                       "could not be read"));
        CHECK_THROWS_AS(gmod::model_buffer_paths(text, "x.gltf"), std::runtime_error);
        json j = gw::gltf(one_box(), "data").json;
        j["accessors"][0]["count"] = 1000; // beyond its buffer view
        CHECK(
            contains(error_of([&] { gmod::build_model(bytes_of(j), "x.gltf", {}); }), "not valid"));
        json draco = gw::gltf(one_box(), "data").json;
        draco["extensionsUsed"] = json::array({"KHR_draco_mesh_compression"});
        draco["extensionsRequired"] = json::array({"KHR_draco_mesh_compression"});
        CHECK(contains(error_of([&] { gmod::build_model(bytes_of(draco), "x.gltf", {}); }),
                       "KHR_draco_mesh_compression"));
    }
}

TEST_CASE("models: nodes moved, a copy's axes, and its size factor") {
    gmod::ModelAsset asset;
    gmod::ModelNode base;
    base.name = "base";
    base.index = 0;
    base.translation = {0.0, 0.0, 5.0};
    gmod::ModelNode arm;
    arm.name = "arm";
    arm.index = 1;
    arm.parent = 0;
    arm.translation = {0.0, 1.0, 2.0};
    asset.nodes = {base, arm};

    std::vector<Mat4> t = gmod::node_transforms(asset, {});
    check_near(moved(t[1], {}), {0.0, 1.0, 7.0});
    // Heading turns the front (+Z) to the right (-X); pitch raises it; roll lowers the
    // right side, so the left (+X) goes up
    t = gmod::node_transforms(asset, {{"arm", {90.0, 0.0, 0.0, {0.0, 0.0, 0.0}}}});
    check_near(moved(t[1], {0.0, 0.0, 1.0}) - moved(t[1], {}), {-1.0, 0.0, 0.0});
    t = gmod::node_transforms(asset, {{"arm", {0.0, 90.0, 0.0, {0.0, 0.0, 0.0}}}});
    check_near(moved(t[1], {0.0, 0.0, 1.0}) - moved(t[1], {}), {0.0, 1.0, 0.0});
    t = gmod::node_transforms(asset, {{"arm", {0.0, 0.0, 90.0, {0.0, 0.0, 0.0}}}});
    check_near(moved(t[1], {1.0, 0.0, 0.0}) - moved(t[1], {}), {0.0, 1.0, 0.0});
    // The parent turned takes its children; an offset in the parent's axes; names it does
    // not have are ignored
    t = gmod::node_transforms(asset, {{"base", {90.0, 0.0, 0.0, {1.0, 0.0, 0.0}}},
                                      {"wheel", {45.0, 0.0, 0.0, {9.0, 9.0, 9.0}}}});
    check_near(moved(t[0], {}), {1.0, 0.0, 5.0});
    check_near(moved(t[1], {}), {-1.0, 1.0, 5.0});
    // After the node's own rotation: a quarter turn about +Y (its +Z to +X) undoes a
    // heading of 90 for the front
    asset.nodes[1].rotation = {0.0, std::sqrt(0.5), 0.0, std::sqrt(0.5)};
    t = gmod::node_transforms(asset, {});
    check_near(moved(t[1], {0.0, 0.0, 1.0}) - moved(t[1], {}), {1.0, 0.0, 0.0});
    t = gmod::node_transforms(asset, {{"arm", {90.0, 0.0, 0.0, {0.0, 0.0, 0.0}}}});
    check_near(moved(t[1], {0.0, 0.0, 1.0}) - moved(t[1], {}), {0.0, 0.0, 1.0});
    // A matrix, column by column, as it is
    asset.nodes[1].matrix = std::array<double, 16>{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 3, 4, 5, 1};
    t = gmod::node_transforms(asset, {});
    check_near(moved(t[1], {1.0, 0.0, 0.0}), {5.0, 4.0, 10.0});

    // glTF's axes on the Earth: +X left (west at heading 0), +Y up, +Z front (north)
    const gvol::Frame frame = gvol::local_frame(10.0, 60.0, 0.0, 30.0);
    const mapglobe::Mat3 axes = gmod::model_axes(frame, 2.0);
    check_near(axes * Vec3{1.0, 0.0, 0.0}, frame.right * -2.0);
    check_near(axes * Vec3{0.0, 1.0, 0.0}, frame.up * 2.0);
    check_near(axes * Vec3{0.0, 0.0, 1.0}, frame.front * 2.0);
    const gvol::Frame north = gvol::local_frame(10.0, 60.0, 0.0);
    CHECK(mapglobe::dot(gmod::model_axes(north, 1.0) * Vec3{0.0, 0.0, 1.0},
                        gm::surface_normal(10.0, 60.001) - gm::surface_normal(10.0, 60.0)) > 0.0);

    // 10 m at 10 km, a view 1000 pixels high with tan(fov / 2) 0.5: 2 pixels across
    CHECK(gmod::size_factor(10.0, 10000.0, 20.0, INF, 0.5, 1000.0) == Approx(10.0));
    CHECK(gmod::size_factor(10.0, 10000.0, 20.0, 5.0, 0.5, 1000.0) == Approx(5.0));
    CHECK(gmod::size_factor(10.0, 10000.0, 1.0, INF, 0.5, 1000.0) == 1.0);
    CHECK(gmod::size_factor(10.0, 10000.0, 0.0, INF, 0.5, 1000.0) == 1.0);
    CHECK(gmod::size_factor(10.0, 10000.0, 0.0, 0.5, 0.5, 1000.0) == 0.5); // at most
}

TEST_CASE("models: picked as drawn: a single-sided sheet's back is not hit, also mirrored") {
    // 60 m sheets 10 m up, seen from above: their front up or down
    const auto sheet = [](float x, bool up, int material) {
        gw::Mesh mesh;
        mesh.material = material;
        mesh.positions = {x - 30, 10, -30, x + 30, 10, -30, x + 30, 10, 30, x - 30, 10, 30};
        const float y = up ? 1.0f : -1.0f;
        mesh.normals = {0, y, 0, 0, y, 0, 0, y, 0, 0, y, 0};
        mesh.indices = up ? std::vector<std::uint32_t>{0, 2, 1, 0, 3, 2}
                          : std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3};
        return mesh;
    };
    gw::Model model;
    gw::Material both;
    both.double_sided = true;
    model.materials = {gw::Material(), both};
    model.meshes = {sheet(80, true, 0), sheet(0, false, 0), sheet(-80, false, 1),
                    sheet(0, true, 0)};
    model.nodes.resize(5);
    for (int k = 0; k < 5; ++k) {
        model.nodes[static_cast<std::size_t>(k)].mesh = k < 4 ? k : 1;
        model.roots.push_back(k);
    }
    // Mirrored: the same side stays the front (glTF)
    model.nodes[3].translation = {0.0, 0.0, 80.0};
    model.nodes[3].scale = {-1.0, 1.0, 1.0};
    model.nodes[4].translation = {0.0, 0.0, -80.0};
    model.nodes[4].scale = {-1.0, 1.0, 1.0};
    ModelHost host;
    host.files["sheets.glb"] = gw::glb(model);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 0.0;
    view.lat = 0.0;
    view.height = 300.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    go::ModelItem item;
    item.model = "sheets.glb";
    scene.add_object(item, "sheets");
    scene.render(device);
    host.run();
    scene.render(device);
    REQUIRE(scene.models.file("sheets.glb")->state == gmod::FILE_READY);
    const auto picked = [&](double east_m, double north_m) {
        const auto at = scene.camera.project(
            gm::geodetic_point(east_m / METRES_PER_DEGREE, north_m / METRES_PER_DEGREE, 10.0));
        REQUIRE(at.in_front);
        return scene.object_at(at.x, at.y);
    };
    using Picked = std::pair<std::string, long long>;
    CHECK(picked(-80.0, 0.0) == Picked{"sheets", 0}); // facing up (glTF's +X is west)
    CHECK(picked(0.0, 0.0).first.empty());            // facing down
    CHECK(picked(80.0, 0.0) == Picked{"sheets", 2});  // facing down, double-sided
    CHECK(picked(0.0, 80.0) == Picked{"sheets", 3});  // facing up, mirrored
    CHECK(picked(0.0, -80.0).first.empty());          // facing down, mirrored
}

TEST_CASE("models: the items refused") {
    go::ModelItem good;
    good.model = "a.glb";
    good.tint = "#80ff0000";
    good.nodes["turret"] = {30.0, 5.0, 0.0, {0.0, 1.0, 0.0}};
    CHECK_NOTHROW(go::validate(good));
    const auto refused = [&](const std::function<void(go::ModelItem&)>& change) {
        go::ModelItem item = good;
        change(item);
        CHECK_THROWS_AS(go::validate(item), std::invalid_argument);
    };
    refused([](go::ModelItem& m) { m.model.clear(); });
    refused([](go::ModelItem& m) { m.lat = 91.0; });
    refused([](go::ModelItem& m) { m.heading = NAN; });
    refused([](go::ModelItem& m) { m.scale = 0.0; });
    refused([](go::ModelItem& m) { m.minimum_pixel_size = -1.0; });
    refused([](go::ModelItem& m) { m.maximum_scale = INF; });
    refused([](go::ModelItem& m) { m.tint = "reddish"; });
    refused([](go::ModelItem& m) { m.nodes["turret"].offset[2] = NAN; });
    refused([](go::ModelItem& m) { m.altitude_mode = "sideways"; });
}

TEST_CASE("models: the scene reads a file once, decodes its image, and draws its copies") {
    ModelHost host;
    host.files["vehicle.glb"] = gw::glb(vehicle());
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.0;
    view.lat = 60.0;
    view.height = 300.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    scene.add_object(copy_at("vehicle.glb", 0.0), "a");
    scene.add_object(copy_at("vehicle.glb", 60.0), "b");
    go::ModelItem seen = copy_at("vehicle.glb", -60.0);
    seen.tint = "#80ffffff";
    scene.add_object(seen, "seen");

    // Read once for its three copies, then parsed on the Host's worker
    scene.render(device);
    CHECK(host.file_reads == std::vector<std::string>{"vehicle.glb"});
    REQUIRE(scene.models.file("vehicle.glb") != nullptr);
    CHECK(scene.models.file("vehicle.glb")->state == gmod::FILE_READING);
    CHECK(scene.is_loading());
    host.run();
    const gmod::ModelFile* file = scene.models.file("vehicle.glb");
    CHECK(file->state == gmod::FILE_IMAGES);
    // Its image decoded by the Host; its buffers made; nothing drawn until it all is
    CHECK(model_draws(scene.render(device)).empty());
    REQUIRE(host.decodes.size() == 1);
    CHECK(host.decodes[0].bytes == std::vector<std::uint8_t>{1, 2, 3, 4});
    CHECK(host.decodes[0].request_id >= gmod::REQUESTS);
    CHECK(file->buffers_made.size() == 3);
    CHECK(scene.is_loading());
    std::vector<std::uint8_t> rgba(4 * 4 * 4, 200);
    scene.image_ready(host.decodes[0].request_id, 4, 4, rgba);
    const gd::Frame frame = scene.render(device);
    CHECK(file->state == gmod::FILE_READY);
    CHECK_FALSE(scene.is_loading());
    const int texture = file->images[0].texture;
    REQUIRE(device.textures.contains(texture));
    CHECK(device.textures.at(texture) == std::pair{4, 4});

    // The copies: placed where the item says, glTF's front north
    const gmod::ModelPart* a = part_of(scene, "a");
    REQUIRE(a != nullptr);
    check_near(a->origin, gm::geodetic_point(10.0, 60.0, 0.0), 1e-12);
    check_near(a->axes * Vec3{0.0, 0.0, 1.0}, gvol::local_frame(10.0, 60.0, 0.0).front, 1e-12);
    CHECK(a->drawing == std::vector<int>{0, 1, 2});
    CHECK(a->factor == 1.0);
    CHECK(a->radius == Approx(std::sqrt(10.0 * 10.0 + 14.0 * 14.0 + 20.0 * 20.0)));

    // Drawn: the two opaque copies together, each primitive one instanced draw; the canopy,
    // and every primitive of the copy seen through, with the translucent meshes
    const std::vector<Drawn> draws = model_draws(frame);
    std::vector<Drawn> opaque;
    std::vector<Drawn> translucent;
    for (const Drawn& d : draws) {
        (d.draw.pipeline == gd::PIPELINE_MODEL ? opaque : translucent).push_back(d);
        CHECK(d.row[40] == 0.0f); // not pulled towards the eye
    }
    REQUIRE(opaque.size() == 2);
    REQUIRE(translucent.size() == 4);
    const Drawn& body = opaque[0];
    CHECK(body.draw.vertex_buffer == file->buffers_made[0][0]);
    CHECK(body.draw.index_buffer == file->buffers_made[0][1]);
    CHECK(body.draw.index_count == 36);
    CHECK(body.draw.instance_count == 2);
    CHECK(body.draw.texture == texture);
    CHECK(body.row[59] == 1.0f); // textured
    CHECK(body.row[32] == Approx(0.8));
    CHECK(body.row[36] == static_cast<float>(gmod::ALPHA_OPAQUE));
    const Drawn& turret = opaque[1];
    CHECK(turret.draw.texture == 0);
    CHECK(turret.row[59] == 0.0f);
    CHECK(turret.row[32] == 1.0f); // glTF's default material
    CHECK(device.buffers.at(body.draw.vertex_buffer).second.size() == 24 * gd::MODEL_VERTEX_BYTES);
    CHECK(device.buffers.at(body.draw.index_buffer).first == gd::BUFFER_INDEX32);
    // The instance rows: each copy's origin in two floats, its axes, size and tint
    const std::vector<float> rows = floats_in(device, body.draw.instance_buffer);
    REQUIRE(rows.size() == 2 * gd::MODEL_INSTANCE_FLOATS);
    std::vector<Vec3> origins;
    for (std::size_t c = 0; c < 2; ++c) {
        const float* row = rows.data() + c * gd::MODEL_INSTANCE_FLOATS;
        origins.push_back({static_cast<double>(row[0]) + row[3],
                           static_cast<double>(row[1]) + row[4],
                           static_cast<double>(row[2]) + row[5]});
        CHECK(row[18] == Approx(a->radius));
        CHECK(row[19] == 0.0f);
        CHECK(row[20] == 1e30f);
        CHECK(row[21] == 1.0f);
        CHECK(row[24] == 1.0f);
    }
    const gmod::ModelPart* b = part_of(scene, "b");
    REQUIRE(b != nullptr);
    CHECK(mapglobe::norm(origins[0] - a->origin) + mapglobe::norm(origins[1] - b->origin) < 0.01);
    int seen_through = 0;
    for (const Drawn& d : translucent) {
        CHECK(d.draw.pipeline == gd::PIPELINE_MODEL_TRANSLUCENT);
        if (d.draw.instance_count == 1) {
            ++seen_through;
            CHECK(floats_in(device, d.draw.instance_buffer)[24] == Approx(128.0 / 255.0));
        } else {
            CHECK(d.draw.instance_count == 2); // the canopy
            CHECK(d.row[36] == static_cast<float>(gmod::ALPHA_BLEND));
            CHECK(d.row[35] == Approx(0.4));
        }
    }
    CHECK(seen_through == 3);
    // The instance buffers are kept while the same copies are drawn
    const int instances = body.draw.instance_buffer;
    CHECK(model_draws(scene.render(device))[0].draw.instance_buffer == instances);
    CHECK(scene.stats.triangles >= 3 * 36);

    SUBCASE("picked: the node hit") {
        CHECK(scene.object_at(400.0, 300.0) == std::pair<std::string, long long>{"a", 1});
        const double lon[2] = {copy_at("", 8.0).lon, copy_at("", 60.0).lon};
        const double lat[2] = {60.0, 60.0};
        const auto points = scene.screen_points(lon, lat);
        REQUIRE(points.seen.at(0));
        CHECK(scene.object_at(points.x[0], points.y[0]) ==
              std::pair<std::string, long long>{"a", 0});
        CHECK(scene.object_at(points.x[1], points.y[1]) ==
              std::pair<std::string, long long>{"b", 1});
        CHECK(scene.object_at(400.0, 50.0).first.empty()); // beside them
    }
    SUBCASE("given a new pose: the same copy stands there, its instances made again") {
        const gmod::ModelPart* before = part_of(scene, "a");
        const std::uint64_t serial = before->serial;
        const go::ModelItem there = copy_at("vehicle.glb", 30.0);
        scene.set_object_pose("a", {there.lon, 60.0, 0.0, 90.0, 0.0, 0.0});
        const std::vector<Drawn> moved_draws = model_draws(scene.render(device));
        const gmod::ModelPart* after = part_of(scene, "a");
        CHECK(after == before);
        CHECK(after->serial == serial);
        CHECK(after->poses == 1);
        check_near(after->origin, gm::geodetic_point(there.lon, 60.0, 0.0));
        check_near(after->axes * Vec3{0.0, 0.0, 1.0},
                   gvol::local_frame(there.lon, 60.0, 0.0, 90.0).front); // glTF's front east
        REQUIRE(!moved_draws.empty());
        CHECK(moved_draws[0].draw.instance_buffer != instances);
        const double lon[1] = {there.lon};
        const double lat[1] = {60.0};
        const auto points = scene.screen_points(lon, lat);
        REQUIRE(points.seen.at(0));
        CHECK(scene.object_at(points.x[0], points.y[0]).first == "a");
        CHECK(scene.object_at(400.0, 300.0).first.empty()); // where it stood
        CHECK(std::get<go::ModelItem>(scene.objects.at("a").item).heading == 90.0);
    }
    SUBCASE("nodes moved") {
        go::ModelItem moved_copy = copy_at("vehicle.glb", 0.0);
        moved_copy.nodes["turret"] = {0.0, 0.0, 0.0, {-8.0, 0.0, 0.0}}; // 8 m to the right
        scene.add_object(moved_copy, "a");
        scene.render(device);
        CHECK(scene.object_at(400.0, 300.0) == std::pair<std::string, long long>{"a", 0});
        const gmod::ModelPart* aside = part_of(scene, "a");
        CHECK(aside->bounds[0].x == Approx(-11.0));
        CHECK(aside->bounds[1].x == Approx(10.0));
    }
    SUBCASE("the minimum pixel size, at most the maximum scale") {
        go::ModelItem far_copy = copy_at("vehicle.glb", 0.0);
        far_copy.lat = 60.01;
        far_copy.minimum_pixel_size = 40.0;
        scene.add_object(far_copy, "far");
        view.height = 50000.0;
        scene.apply_view_state(view);
        scene.render(device);
        const gmod::ModelPart* far = part_of(scene, "far");
        REQUIRE(far != nullptr);
        const double expected =
            gmod::size_factor(far->radius, mapglobe::norm(far->origin - scene.camera.eye()), 40.0,
                              INF, scene.camera.tan_half_fov(), 600.0);
        CHECK(expected > 10.0);
        CHECK(far->factor == Approx(expected));
        CHECK(part_of(scene, "a")->factor == 1.0);
        CHECK(far->high == Approx(far->radius * far->factor));
        far_copy.maximum_scale = 3.0;
        scene.add_object(far_copy, "far");
        scene.render(device);
        CHECK(part_of(scene, "far")->factor == 3.0);
        // Its row: the shader works it out the same way
        bool found = false;
        for (const Drawn& d : model_draws(scene.render(device))) {
            if (d.draw.pipeline == gd::PIPELINE_MODEL && d.draw.instance_count == 3) {
                const std::vector<float> three = floats_in(device, d.draw.instance_buffer);
                for (std::size_t c = 0; c < 3; ++c) {
                    found = found || (three[c * gd::MODEL_INSTANCE_FLOATS + 19] == 40.0f &&
                                      three[c * gd::MODEL_INSTANCE_FLOATS + 20] == 3.0f);
                }
            }
        }
        CHECK(found);
    }
    SUBCASE("in the air") {
        go::ModelItem air = copy_at("vehicle.glb", 30.0);
        air.alt = 120.0;
        scene.add_object(air, "air");
        scene.render(device);
        const gmod::ModelPart* up = part_of(scene, "air");
        REQUIRE(up != nullptr);
        CHECK(up->height == 120.0);
        check_near(up->origin, gm::geodetic_point(air.lon, 60.0, 120.0), 1e-12);
    }
    SUBCASE("lit: they cast shadows") {
        scene.set_lighting(true);
        int cast = 0;
        for (int i = 0; i < 5 && cast == 0; ++i) {
            const gd::Frame lit = scene.render(device);
            if (lit.passes.size() == 2) {
                cast = count_pipeline(lit.passes[0], gd::PIPELINE_MODEL_SHADOW);
                for (const gd::DepthSlice& slice : lit.passes[0].slices) {
                    for (const gd::DrawCommand& d : slice.draws) {
                        if (d.pipeline == gd::PIPELINE_MODEL_SHADOW) {
                            CHECK(d.instance_count == 2); // the opaque copies; the canopy not
                        }
                    }
                }
            }
        }
        CHECK(cast > 0);
        CHECK(cast % 2 == 0); // the body and the turret in each cascade
    }
    SUBCASE("made again after the GPU was lost") {
        scene.gpu_lost();
        CHECK(scene.is_loading());
        CHECK(model_draws(scene.render(device)).empty());
        REQUIRE(host.decodes.size() == 2);
        scene.image_ready(host.decodes[1].request_id, 2, 2, std::vector<std::uint8_t>(16, 9));
        const std::vector<Drawn> again = model_draws(scene.render(device));
        CHECK(again.size() == 6);
        const int made = scene.models.file("vehicle.glb")->images[0].texture;
        CHECK(made != texture);
        CHECK(device.textures.at(made) == std::pair{2, 2});
    }
    SUBCASE("an image that cannot be decoded leaves its texture out") {
        scene.gpu_lost();
        scene.render(device);
        scene.image_failed(host.decodes[1].request_id, true, 0.0);
        const std::vector<Drawn> again = model_draws(scene.render(device));
        REQUIRE(again.size() == 6);
        CHECK(again[0].draw.texture == 0);
        CHECK(again[0].row[59] == 0.0f);
    }
    SUBCASE("given back when no copy shows it") {
        std::vector<int> buffers;
        for (const auto& made : file->buffers_made) {
            buffers.insert(buffers.end(), made.begin(), made.end());
        }
        for (const auto& [key, group] : scene.models.groups) {
            buffers.insert(buffers.end(), group.buffers.begin(), group.buffers.end());
        }
        scene.remove_object_id("a");
        scene.render(device);
        CHECK(device.textures.contains(texture));
        scene.remove_object_id("b");
        scene.remove_object_id("seen");
        scene.render(device);
        CHECK_FALSE(device.textures.contains(texture));
        for (const int handle : buffers) {
            CHECK_FALSE(device.buffers.contains(handle));
        }
        CHECK(scene.models.files.empty());
        CHECK(scene.models.groups.empty());
    }
    SUBCASE("a file that cannot be read, or is not glTF, fails; added again, it is read again") {
        host.files["bad.glb"] = {'n', 'o'};
        scene.add_object(copy_at("missing.glb", 20.0), "missing");
        scene.add_object(copy_at("bad.glb", -20.0), "bad");
        scene.render(device);
        host.run();
        CHECK(scene.models.file("missing.glb")->state == gmod::FILE_FAILED);
        CHECK(scene.models.file("missing.glb")->error == "the model file could not be read");
        CHECK(scene.models.file("bad.glb")->state == gmod::FILE_FAILED);
        CHECK(contains(scene.models.file("bad.glb")->error, "could not be read: "));
        CHECK_FALSE(scene.is_loading());
        const std::size_t reads = host.file_reads.size();
        scene.render(device);
        CHECK(host.file_reads.size() == reads);
        CHECK(scene.object_at(400.0, 300.0).first == "a"); // the others still drawn
        host.files["missing.glb"] = gw::glb(one_box());
        scene.add_object(copy_at("missing.glb", 20.0), "missing");
        scene.render(device);
        CHECK(host.file_reads.size() == reads + 1);
        host.run();
        scene.render(device);
        CHECK(scene.models.file("missing.glb")->state == gmod::FILE_READY); // no images
    }
    SUBCASE("a .gltf with its buffer and an image beside it") {
        gw::Gltf made = gw::gltf(vehicle(), "vehicle%20data.bin");
        made.json["images"][0] = {{"uri", "paint%20a.png"}};
        host.files["models/vehicle.gltf"] = bytes_of(made.json);
        host.files["models/vehicle data.bin"] = made.bin;
        scene.add_object(copy_at("models/vehicle.gltf", 30.0), "beside");
        scene.render(device);
        host.run();
        CHECK(host.file_reads == std::vector<std::string>{"vehicle.glb", "models/vehicle.gltf",
                                                          "models/vehicle data.bin"});
        scene.render(device);
        REQUIRE(host.image_reads.size() == 1);
        CHECK(host.image_reads[0].first == "models/paint a.png");
        scene.image_ready(host.image_reads[0].second, 1, 1, std::vector<std::uint8_t>(4, 255));
        scene.render(device);
        CHECK(scene.models.file("models/vehicle.gltf")->state == gmod::FILE_READY);
        // Without its buffer it fails
        host.files.erase("models/vehicle data.bin");
        scene.remove_object_id("beside");
        scene.render(device);
        CHECK(scene.models.file("models/vehicle.gltf") == nullptr);
        scene.add_object(copy_at("models/vehicle.gltf", 30.0), "beside");
        scene.render(device);
        host.run();
        CHECK(scene.models.file("models/vehicle.gltf")->state == gmod::FILE_FAILED);
        CHECK(contains(scene.models.file("models/vehicle.gltf")->error, "vehicle data.bin"));
    }
}

TEST_CASE("models: a sphere with an image, a model made here") {
    const std::array<double, 3> radii = {3.0, 4.0, 5.0}; // right, front, up
    const gmod::ModelAsset asset = gmod::sphere_model(radii, "moon.png", true);
    REQUIRE(asset.nodes.size() == 1);
    CHECK(asset.nodes[0].index == -1);
    CHECK(asset.nodes[0].primitives == std::vector<int>{0});
    REQUIRE(asset.primitives.size() == 1);
    const gmod::ModelPrimitive& p = asset.primitives[0];
    const int columns = gmod::SPHERE_COLUMNS;
    const int rows = gmod::SPHERE_ROWS;
    CHECK(p.positions.size() == static_cast<std::size_t>((columns + 1) * (rows + 1)));
    CHECK(p.indices.size() ==
          static_cast<std::size_t>(3 * (2 * columns * (rows - 2) + 2 * columns)));
    CHECK(asset.triangle_count == p.indices.size() / 3);
    CHECK(p.low == std::array<double, 3>{-3.0, -5.0, -4.0}); // glTF's x left, y up, z front
    CHECK(p.high == std::array<double, 3>{3.0, 5.0, 4.0});
    REQUIRE(asset.materials.size() == 2);
    CHECK(asset.materials[0].texture == 0);
    CHECK(asset.materials[0].wrap == std::array<int, 2>{gmod::WRAP_REPEAT, gmod::WRAP_CLAMP});
    CHECK(asset.materials[0].alpha_mode == gmod::ALPHA_OPAQUE);
    CHECK_FALSE(asset.materials[0].double_sided);
    CHECK_FALSE(asset.materials[0].unlit);
    CHECK(gmod::sphere_model(radii, "sun.png", false).materials[0].unlit);
    REQUIRE(asset.images.size() == 1);
    CHECK(asset.images[0].path == "moon.png");
    CHECK(asset.images[0].bytes.empty());
    // Every point on the ellipsoid, its normal the ellipsoid's, outwards
    for (std::size_t v = 0; v < p.positions.size(); ++v) {
        const std::array<float, 8> f = vertex(p, v);
        const double x = f[0] / 3.0;
        const double y = f[1] / 5.0;
        const double z = f[2] / 4.0;
        CHECK(x * x + y * y + z * z == Approx(1.0).epsilon(1e-6));
        const Vec3 n{f[3], f[4], f[5]};
        CHECK(mapglobe::norm(n) == Approx(1.0).epsilon(1e-6));
        const Vec3 along{f[0] / 9.0, f[1] / 25.0, f[2] / 16.0};
        check_near(n, along * (1.0 / mapglobe::norm(along)), 1e-5);
        CHECK(p.vertices[v * gd::MODEL_VERTEX_BYTES + 35] == 255);
    }
    // The image's middle at its front, 90 east at its left (+X), its top at the top
    const auto point_at = [&](int i, int j) {
        const std::array<float, 8> f =
            vertex(p, static_cast<std::size_t>(j) * (columns + 1) + static_cast<std::size_t>(i));
        return std::array<double, 5>{f[0], f[1], f[2], f[6], f[7]};
    };
    const auto middle = point_at(columns / 2, rows / 2);
    CHECK(middle[0] == Approx(0.0).epsilon(1e-6));
    CHECK(middle[1] == Approx(0.0).epsilon(1e-6));
    CHECK(middle[2] == Approx(4.0));
    CHECK(middle[3] == Approx(0.5));
    CHECK(middle[4] == Approx(0.5));
    const auto east = point_at(3 * columns / 4, rows / 2);
    CHECK(east[0] == Approx(3.0));
    CHECK(east[3] == Approx(0.75));
    const auto top = point_at(5, 0);
    CHECK(top[1] == Approx(5.0));
    CHECK(top[3] == Approx(5.5 / columns)); // a pole's point: the middle of its column
    CHECK(top[4] == 0.0);
    CHECK(point_at(0, 3)[3] == 0.0);
    CHECK(point_at(columns, 3)[3] == 1.0); // the seam: two points
    // Anticlockwise seen from outside, none of them flat
    int outwards = 0;
    for (std::size_t k = 0; k < p.indices.size(); k += 3) {
        const auto corner = [&](std::size_t c) {
            const auto& q = p.positions[p.indices[k + c]];
            return Vec3{q[0], q[1], q[2]};
        };
        const Vec3 face = mapglobe::cross(corner(1) - corner(0), corner(2) - corner(0));
        const Vec3 centre = (corner(0) + corner(1) + corner(2)) * (1.0 / 3.0);
        outwards += mapglobe::dot(face, centre) > 0.0 ? 1 : 0;
    }
    CHECK(outwards == static_cast<int>(p.indices.size() / 3));
    // Named by its image, radii and light
    const std::string key = gmod::sphere_model_key(radii, "moon.png", true);
    CHECK(key == gmod::sphere_model_key(radii, "moon.png", true));
    CHECK(key != gmod::sphere_model_key(radii, "moon.png", false));
    CHECK(key != gmod::sphere_model_key({3.0, 4.0, 5.5}, "moon.png", true));
    CHECK(key != gmod::sphere_model_key(radii, "sun.png", true));
    CHECK(key != "moon.png");

    // The scene: a sphere of 100 km 1000 km over the middle of the view
    ModelHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.0;
    view.lat = 60.0;
    view.height = 3000000.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    go::SphereItem moon;
    moon.lon = 10.0;
    moon.lat = 60.0;
    moon.alt = 1000000.0;
    moon.radius = 100000.0;
    moon.pitch = -90.0; // its front (longitude 0) down
    moon.image = "moon.png";
    moon.colour = "";
    scene.add_object(moon, "moon");
    go::SphereItem twin = moon;
    twin.lon = 11.0;
    scene.add_object(twin, "twin");
    scene.render(device);
    CHECK(host.file_reads.empty());        // made, not read
    REQUIRE(host.image_reads.size() == 1); // its image read once for both
    CHECK(host.image_reads[0].first == "moon.png");
    const std::string moon_key = gmod::sphere_model_key({1e5, 1e5, 1e5}, "moon.png", true);
    const gmod::ModelFile* file = scene.models.file(moon_key);
    REQUIRE(file != nullptr);
    CHECK(file->state == gmod::FILE_IMAGES);
    CHECK(scene.is_loading());
    CHECK(scene.meshes.sets.empty()); // no fill
    scene.image_ready(host.image_reads[0].second, 8, 4, std::vector<std::uint8_t>(8 * 4 * 4, 180));
    const gd::Frame frame = scene.render(device);
    CHECK(file->state == gmod::FILE_READY);
    CHECK_FALSE(scene.is_loading());
    const int texture = file->images[0].texture;
    REQUIRE(device.textures.contains(texture));
    CHECK(device.textures.at(texture) == std::pair{8, 4});
    const std::vector<Drawn> draws = model_draws(frame);
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].draw.pipeline == gd::PIPELINE_MODEL);
    CHECK(draws[0].draw.instance_count == 2);
    CHECK(draws[0].draw.texture == texture);
    CHECK(draws[0].draw.index_count == static_cast<int>(p.indices.size()));
    CHECK(draws[0].row[59] == 1.0f); // textured
    CHECK(draws[0].row[39] == 0.0f); // lit
    CHECK(draws[0].row[61] == static_cast<float>(gmod::WRAP_CLAMP));
    // Placed as the item says: its front (glTF's +Z) down, its top (+Y) north
    const gmod::ModelPart* part = part_of(scene, "moon");
    REQUIRE(part != nullptr);
    CHECK(part->set_id.second == "image");
    const gvol::Frame local = gvol::local_frame(10.0, 60.0, 1000000.0);
    check_near(part->origin, local.origin, 1e-12);
    check_near(part->axes * Vec3{0.0, 0.0, 1.0}, local.up * -1.0, 1e-9);
    check_near(part->axes * Vec3{0.0, 1.0, 0.0}, local.front, 1e-9);
    CHECK(part->radius == Approx(std::sqrt(3.0) * 1e5));
    // Picked with the index -1
    const auto picked = scene.object_at(400.0, 300.0);
    CHECK(picked == std::pair<std::string, long long>{"moon", -1});

    SUBCASE("moved by a pose, not made again") {
        scene.set_object_pose("moon", {10.0, 60.5, 1000000.0, 0.0, -90.0, 0.0});
        CHECK(part_of(scene, "moon") == part);
        check_near(part->origin, gvol::local_frame(10.0, 60.5, 1000000.0).origin, 1e-12);
        scene.render(device);
        CHECK(host.image_reads.size() == 1);
    }
    SUBCASE("another size or light: another model, its image read for it") {
        go::SphereItem sun = moon;
        sun.lon = 9.0;
        sun.lit = false;
        sun.image = "moon.png";
        scene.add_object(sun, "sun");
        scene.render(device);
        REQUIRE(host.image_reads.size() == 2);
        scene.image_ready(host.image_reads[1].second, 1, 1, std::vector<std::uint8_t>(4, 255));
        const std::vector<Drawn> both = model_draws(scene.render(device));
        REQUIRE(both.size() == 2);
        int unlit = 0;
        for (const Drawn& d : both) {
            unlit += d.row[39] == 1.0f ? 1 : 0;
        }
        CHECK(unlit == 1);
    }
    SUBCASE("without its image: its fill, as before") {
        moon.image = "";
        scene.add_object(moon, "moon");
        scene.render(device);
        CHECK(part_of(scene, "moon") == nullptr);
        CHECK(scene.meshes.sets.size() == 1);
    }
    SUBCASE("given back when no sphere shows it; made again after the GPU was lost") {
        scene.gpu_lost();
        scene.render(device);
        REQUIRE(host.image_reads.size() == 2); // read again
        scene.image_ready(host.image_reads[1].second, 8, 4, std::vector<std::uint8_t>(128, 90));
        scene.render(device);
        CHECK(file->state == gmod::FILE_READY);
        const int again = file->images[0].texture;
        CHECK(device.textures.contains(again));
        scene.remove_object_id("moon");
        scene.remove_object_id("twin");
        scene.render(device);
        CHECK_FALSE(device.textures.contains(again));
        CHECK(scene.models.files.empty());
    }
}
