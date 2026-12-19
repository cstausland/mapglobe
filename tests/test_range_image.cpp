// The range image: each pixel's distance from the eye, from the camera's depth pass (one
// depth target a slice, drawn with the depth pipelines) and a range pass into a colour
// target before the screen's; the depth constants it reads them with; the frame unchanged
// when it is off; the targets made at the view's size and given back.

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <set>
#include <vector>

namespace {

namespace gd = mapglobe::globe_device;
namespace gdepth = mapglobe::globe_depth;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
using mapglobe::Mat4;

/// 3 km over Lofoten looking north, low, slices of far / near 100 at most: several; a mesh
/// in view.
void look_north(gs::GlobeScene& scene) {
    scene.resize(800, 600, 1.0);
    scene.set_depth_slicing(gdepth::DEPTH_RANGE, 100.0);
    gs::ViewState view;
    view.lon = 15.0;
    view.lat = 67.85;
    view.height = 3000.0;
    view.heading = 0.0;
    view.tilt = 75.0;
    scene.apply_view_state(view);
    go::MeshItem mesh;
    mesh.points = {{14.99, 67.9, 500.0}, {15.01, 67.9, 500.0}, {15.0, 67.9, 900.0}};
    mesh.triangles = {{0, 1, 2}};
    mesh.altitude_mode = "ellipsoid";
    scene.add_object(mesh, "fin");
}

int count_pipeline(const gd::RenderPass& pass, int pipeline) {
    int count = 0;
    for (const gd::DepthSlice& slice : pass.slices) {
        for (const gd::DrawCommand& draw : slice.draws) {
            count += draw.pipeline == pipeline ? 1 : 0;
        }
    }
    return count;
}

/// The bytes of the range pass's clear colour, as a device writes them.
std::array<int, 4> clear_bytes(const gd::Rgba& colour) {
    std::array<int, 4> bytes{};
    for (std::size_t k = 0; k < 4; ++k) {
        bytes[k] = static_cast<int>(colour[k] * 255.0 + 0.5);
    }
    return bytes;
}

} // namespace

TEST_CASE("range image: the view depth comes back from a depth, on every device") {
    const Mat4 projection = gm::perspective_gl(40.0, 4.0 / 3.0, 10.0, 50000.0);
    Mat4 zero_to_one = Mat4::identity(); // as Direct3D's, Metal's and Vulkan's correction
    zero_to_one.m[2][2] = 0.5;
    zero_to_one.m[2][3] = 0.5;
    for (const Mat4& correction : {Mat4::identity(), zero_to_one}) {
        const Mat4 p = correction * projection;
        const bool gl = correction.m[2][2] > 0.75;
        const auto [k1, k2] = gdepth::view_depth_constants(p, correction);
        for (const double t : {10.0, 37.5, 1234.0, 49999.0}) {
            // The depth the device writes for a view depth t: z_clip / w at w = t
            const double z_ndc = (p.m[2][2] * -t + p.m[2][3]) / t;
            const double d = gl ? 0.5 * z_ndc + 0.5 : z_ndc;
            CHECK(k1 / (d - k2) == doctest::Approx(t).epsilon(1e-9));
        }
    }
}

TEST_CASE("range image: depth passes for every slice, then the distances, then the screen") {
    gd::Host host;
    gs::GlobeScene scene(host);
    gd::RecordingDevice device;
    look_north(scene);
    scene.render(device); // the chunks uploaded
    const gd::Frame plain = scene.render(device);
    REQUIRE(plain.passes.size() == 1);
    CHECK(scene.range_image_target() == 0);
    CHECK(device.colour_targets.empty());
    CHECK(device.depth_targets.empty());

    scene.set_range_image(true);
    gd::Frame frame = scene.render(device);
    const gd::RenderPass& screen = frame.passes.back();
    const std::size_t slices = screen.slices.size();
    REQUIRE(slices >= 2);
    REQUIRE(frame.passes.size() == slices + 2);
    // The camera's depth passes, with the depth pipelines (the shadow ones' without bias)
    std::vector<int> depth;
    int fins = 0;
    for (std::size_t k = 0; k < slices; ++k) {
        const gd::RenderPass& pass = frame.passes[k];
        CHECK(device.depth_targets.contains(pass.target));
        CHECK(device.textures.at(pass.target) == std::pair{800, 600});
        CHECK(count_pipeline(pass, gd::PIPELINE_SURFACE_DEPTH) > 0);
        CHECK(count_pipeline(pass, gd::PIPELINE_SURFACE_SHADOW) == 0);
        fins += count_pipeline(pass, gd::PIPELINE_MESH_DEPTH);
        depth.push_back(pass.target);
    }
    CHECK(fins >= 1); // the fin, in the slices it reaches
    // The distances: one draw a slice, far first, each reading its slice's depth target with
    // its slice's constants, into a colour target cleared to +infinity
    const gd::RenderPass& range = frame.passes[slices];
    CHECK(range.target == scene.range_image_target());
    CHECK(device.colour_targets.contains(range.target));
    CHECK(device.textures.at(range.target) == std::pair{800, 600});
    CHECK(clear_bytes(range.clear_color) == std::array<int, 4>{0x00, 0x00, 0x80, 0x7f});
    REQUIRE(range.slices.size() == 1);
    const gd::DepthSlice& draws = range.slices[0];
    REQUIRE(draws.draws.size() == slices);
    REQUIRE(draws.draw_uniforms.size() == slices * gd::DRAW_UNIFORM_FLOATS);
    for (std::size_t k = 0; k < slices; ++k) {
        CHECK(draws.draws[k].pipeline == gd::PIPELINE_RANGE);
        CHECK(draws.draws[k].depth_texture == depth[k]);
        const auto [k1, k2] =
            gdepth::view_depth_constants(screen.slices[k].projection, device.caps.clip_correction);
        CHECK(draws.draw_uniforms[k * gd::DRAW_UNIFORM_FLOATS] == static_cast<float>(k1));
        CHECK(draws.draw_uniforms[k * gd::DRAW_UNIFORM_FLOATS + 1] == static_cast<float>(k2));
    }
    // The screen's pass as without it
    REQUIRE(screen.slices.size() == plain.passes[0].slices.size());
    for (std::size_t k = 0; k < slices; ++k) {
        CHECK(screen.slices[k].draws.size() == plain.passes[0].slices[k].draws.size());
        CHECK(screen.slices[k].draw_uniforms == plain.passes[0].slices[k].draw_uniforms);
    }

    SUBCASE("kept from frame to frame") {
        const int target = scene.range_image_target();
        frame = scene.render(device);
        CHECK(scene.range_image_target() == target);
        CHECK(frame.passes[slices].target == target);
        CHECK(device.colour_targets.size() == 1);
    }
    SUBCASE("a larger view: made again") {
        const int target = scene.range_image_target();
        scene.resize(1000, 700, 1.5);
        frame = scene.render(device);
        CHECK_FALSE(device.textures.contains(target));
        CHECK(device.textures.at(scene.range_image_target()) == std::pair{1500, 1050});
        CHECK(device.textures.at(frame.passes[0].target) == std::pair{1500, 1050});
    }
    SUBCASE("off: the targets given back, the frame as before") {
        scene.set_range_image(false);
        frame = scene.render(device);
        CHECK(frame.passes.size() == 1);
        CHECK(scene.range_image_target() == 0);
        CHECK(device.colour_targets.empty());
        CHECK(device.depth_targets.empty());
        CHECK(frame.passes[0].slices.back().draw_uniforms ==
              plain.passes[0].slices.back().draw_uniforms);
    }
    SUBCASE("the GPU lost: made again on the next") {
        gd::RecordingDevice next;
        scene.gpu_lost();
        CHECK(scene.range_image_target() == 0);
        frame = scene.render(next);
        CHECK(next.colour_targets.contains(scene.range_image_target()));
        CHECK(frame.passes.size() == slices + 2);
    }
    SUBCASE("without depth targets: none") {
        gd::RecordingDevice plain_device;
        plain_device.caps.depth_targets = false;
        scene.gpu_lost();
        frame = scene.render(plain_device);
        CHECK(frame.passes.size() == 1);
        CHECK(scene.range_image_target() == 0);
        CHECK(plain_device.colour_targets.empty());
    }
    SUBCASE("with a volume: the same depth targets for both") {
        go::Grid3DItem cloud;
        cloud.frame = mapglobe::globe_grids::LonLatFrame{14.9, 67.95, 0.05, 0.05};
        cloud.cols = 4;
        cloud.rows = 3;
        cloud.heights = {500.0, 1000.0, 1500.0};
        cloud.levels.assign(36, 0.5f);
        cloud.colours = {"#330000ff", "#ccff0000"};
        scene.add_object(cloud, "cloud");
        frame = scene.render(device);
        REQUIRE(frame.passes.size() == frame.passes.back().slices.size() + 2);
        std::set<int> read;
        for (const gd::DepthSlice& slice : frame.passes.back().slices) {
            for (const gd::DrawCommand& draw : slice.draws) {
                if (draw.pipeline == gd::PIPELINE_VOLUME) {
                    read.insert(draw.depth_texture);
                }
            }
        }
        REQUIRE_FALSE(read.empty());
        std::set<int> drawn;
        for (std::size_t k = 0; k + 2 < frame.passes.size(); ++k) {
            drawn.insert(frame.passes[k].target);
        }
        for (const int target : read) {
            CHECK(drawn.contains(target));
        }
        CHECK(device.depth_targets.size() == frame.passes.back().slices.size());
    }
}
