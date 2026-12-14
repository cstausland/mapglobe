// 3D grids seen as clouds (globe_grids3d): the texels and the table, the box round a
// volume, the camera's depth pass, and the scene's frame with a volume in it.

#include <doctest/doctest.h>

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_scene.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace g3 = mapglobe::globe_grids3d;
namespace gm = mapglobe::globe_math;
namespace gs = mapglobe::globe_scene;
using mapglobe::Mat4;
using mapglobe::Vec3;

namespace {

constexpr float NONE = std::numeric_limits<float>::quiet_NaN();

/// 4 x 3 cells and three layers at 100, 200 and 400 m over southern Norway.
g3::Volume small_volume() {
    g3::Volume v;
    v.frame = {10.0, 60.0, 0.1, 0.05};
    v.cols = 4;
    v.rows = 3;
    v.heights = {100.0, 200.0, 400.0};
    v.levels.assign(36, 0.5f);
    v.levels[5] = NONE;
    v.levels[7] = -0.5f;
    v.colours = {{0.0, 0.0, 1.0, 0.2}, {1.0, 0.0, 0.0, 0.8}};
    v.below = {0.0, 1.0, 0.0, 0.5};
    return v;
}

/// A texel's level as the shader reads it: red and green, over blue.
double decoded(double red, double green, double blue) {
    return 2.0 * (256.0 * red + green) / (257.0 * blue) - 1.0;
}

} // namespace

TEST_CASE("grids3d: levels as 16 bits, times the coverage") {
    CHECK(g3::level_bits(-1.0f) == 0);
    CHECK(g3::level_bits(1.0f) == 65535);
    CHECK(g3::level_bits(0.0f) == 32768);
    CHECK(g3::level_bits(-3.0f) == 0); // clamped
    CHECK(g3::level_bits(2.0f) == 65535);

    const g3::Volume v = small_volume();
    const std::vector<std::uint8_t> t = g3::texels(v);
    REQUIRE(t.size() == 36 * 4);
    const std::uint16_t half = g3::level_bits(0.5f);
    CHECK(t[0] == (half >> 8));
    CHECK(t[1] == (half & 0xFF));
    CHECK(t[2] == 255);
    CHECK(t[3] == 255);
    // NaN: nothing, and no coverage
    CHECK(t[5 * 4] == 0);
    CHECK(t[5 * 4 + 1] == 0);
    CHECK(t[5 * 4 + 2] == 0);
    // As the shader reads them, one texel and the mean of two (a linear filter)
    auto unit = [&](std::size_t i, int k) {
        return t[i * 4 + static_cast<std::size_t>(k)] / 255.0;
    };
    CHECK(decoded(unit(0, 0), unit(0, 1), unit(0, 2)) == doctest::Approx(0.5).epsilon(1e-4));
    CHECK(decoded(unit(7, 0), unit(7, 1), unit(7, 2)) == doctest::Approx(-0.5).epsilon(1e-4));
    const double mean = decoded(0.5 * (unit(0, 0) + unit(7, 0)), 0.5 * (unit(0, 1) + unit(7, 1)),
                                0.5 * (unit(0, 2) + unit(7, 2)));
    CHECK(mean == doctest::Approx(0.0).epsilon(1e-4));
    // Beside a cell without a value: the level of the one that has, half covered
    const double red = 0.5 * unit(0, 0);
    const double green = 0.5 * unit(0, 1);
    const double blue = 0.5 * unit(0, 2);
    CHECK(blue == doctest::Approx(0.5));
    CHECK(decoded(red, green, blue) == doctest::Approx(0.5).epsilon(1e-4));
}

TEST_CASE("grids3d: layers between their heights, and the table") {
    const g3::Volume v = small_volume();
    const auto [bottom, top] = g3::vertical_edges(v);
    CHECK(bottom == 50.0);
    CHECK(top == 500.0);
    CHECK(g3::layer_at(v, 100.0) == 0.0);
    CHECK(g3::layer_at(v, 150.0) == 0.5);
    CHECK(g3::layer_at(v, 300.0) == 1.5);
    CHECK(g3::layer_at(v, 400.0) == 2.0);
    CHECK(g3::layer_at(v, 50.0) == -0.5);
    CHECK(g3::layer_at(v, 500.0) == 2.5);

    const std::vector<std::uint8_t> t = g3::table(v);
    REQUIRE(t.size() == static_cast<std::size_t>(g3::TABLE_WIDTH) * g3::TABLE_ROWS * 4);
    // Row 0: the colours, the below colour after them
    CHECK(t[0] == 0);
    CHECK(t[2] == 255);
    CHECK(t[3] == 51);
    CHECK(t[4] == 255);
    CHECK(t[7] == 204);
    CHECK(t[9] == 255);
    CHECK(t[11] == 128);
    // Row 1: the layer at heights from the bottom to the top
    auto entry = [&](int i) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, t.data() + (static_cast<std::size_t>(g3::TABLE_WIDTH) + i) * 4, 4);
        return std::bit_cast<float>(bits);
    };
    CHECK(entry(0) == -0.5f);
    CHECK(entry(g3::TABLE_WIDTH - 1) == 2.5f);
    const double h = bottom + (top - bottom) * 1000 / (g3::TABLE_WIDTH - 1);
    CHECK(entry(1000) == doctest::Approx(g3::layer_at(v, h)));
}

TEST_CASE("grids3d: volumes are checked") {
    g3::Volume v = small_volume();
    CHECK_NOTHROW(g3::check(v));
    auto refused = [](g3::Volume bad) {
        CHECK_THROWS_AS(g3::check(bad), std::invalid_argument);
    };
    g3::Volume one_layer = v;
    one_layer.heights = {100.0};
    one_layer.levels.resize(12);
    refused(one_layer);
    g3::Volume falling = v;
    falling.heights = {100.0, 300.0, 200.0};
    refused(falling);
    g3::Volume short_levels = v;
    short_levels.levels.pop_back();
    refused(short_levels);
    g3::Volume flat = v;
    flat.frame.dlat = 0.0;
    refused(flat);
    g3::Volume no_colours = v;
    no_colours.colours.clear();
    refused(no_colours);
    g3::Volume clear = v;
    clear.opacity_distance = 0.0;
    refused(clear);
    g3::Volume wide = v;
    wide.cols = g3::MAX_CELLS_ALONG + 1;
    wide.levels.resize(static_cast<std::size_t>(wide.cols) * 9);
    refused(wide);
}

TEST_CASE("grids3d: the box holds the volume") {
    g3::Volume v = small_volume();
    v.frame = {5.0, 70.0, 1.0, -0.5}; // wide, north to south
    v.cols = 20;
    v.rows = 30;
    v.heights = {1000.0, 5000.0, 9000.0};
    v.levels.assign(20 * 30 * 3, 0.5f);
    const g3::Bounds box = g3::bounds(v);
    // Points on the volume's edges and inside it
    for (double fx : {0.0, 0.3, 0.5, 1.0}) {
        for (double fy : {0.0, 0.5, 0.7, 1.0}) {
            for (double h : {-1000.0, 1000.0, 11000.0}) {
                const double lon = 4.5 + 20.0 * fx;
                const double lat = 70.25 - 15.0 * fy;
                const Vec3 q = box.axes * (gm::geodetic_point(lon, lat, h) - box.centre);
                for (int k = 0; k < 3; ++k) {
                    CHECK(std::abs(q[k]) <= box.half[k]);
                }
            }
        }
    }
    CHECK(box.cell.z == 4000.0);
    CHECK(box.cell.y == doctest::Approx(0.5 * 3.14159265 / 180.0 * 6378137.0));
    CHECK(g3::corners(box).size() == 8);
}

TEST_CASE("grids3d: the camera's depth pass draws a slice's opaque draws again") {
    gd::DepthSlice slice(1.0, 1000.0, 1.0, 500.0, Mat4::identity(), {0.5, 1.0}, true);
    auto draw = [](int pipeline, int vertex, int index) {
        gd::DrawCommand d;
        d.pipeline = pipeline;
        d.vertex_buffer = vertex;
        d.index_buffer = index;
        d.index_count = 6;
        d.texture = 99;
        return d;
    };
    std::vector<gd::DrawCommand> draws = {
        draw(gd::PIPELINE_SKY, 0, 0),       draw(gd::PIPELINE_SURFACE, 1, 2),
        draw(gd::PIPELINE_SURFACE, 1, 2), // the same tile's next layer
        draw(gd::PIPELINE_SURFACE, 3, 2),   draw(gd::PIPELINE_LINE, 4, 0),
        draw(gd::PIPELINE_MESH, 5, 6),      draw(gd::PIPELINE_MESH_TRANSLUCENT, 7, 8),
        draw(gd::PIPELINE_MODEL, 9, 10),    draw(gd::PIPELINE_MODEL_TRANSLUCENT, 11, 12),
        draw(gd::PIPELINE_BILLBOARD, 13, 0)};
    std::vector<gd::Row> rows(draws.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i][0] = static_cast<double>(i);
    }
    slice.add(draws, rows);
    slice.finish();
    const gd::RenderPass pass = g3::camera_depth_pass(slice, 42);
    CHECK(pass.target == 42);
    REQUIRE(pass.slices.size() == 1);
    const gd::DepthSlice& out = pass.slices[0];
    CHECK(out.depth_range == std::array<double, 2>{0.0, 1.0});
    CHECK_FALSE(out.clear_depth);
    CHECK(out.cut_far == 500.0);
    REQUIRE(out.draws.size() == 4);
    CHECK(out.draws[0].pipeline == gd::PIPELINE_SURFACE_SHADOW);
    CHECK(out.draws[1].pipeline == gd::PIPELINE_SURFACE_SHADOW);
    CHECK(out.draws[1].vertex_buffer == 3);
    CHECK(out.draws[2].pipeline == gd::PIPELINE_MESH_SHADOW);
    CHECK(out.draws[3].pipeline == gd::PIPELINE_MODEL_SHADOW);
    CHECK(out.draws[0].texture == 0);
    REQUIRE(out.draw_uniforms.size() == 4 * gd::DRAW_UNIFORM_FLOATS);
    // Their own rows
    CHECK(out.draw_uniforms[0] == 1.0f);
    CHECK(out.draw_uniforms[gd::DRAW_UNIFORM_FLOATS] == 3.0f);
    CHECK(out.draw_uniforms[2 * gd::DRAW_UNIFORM_FLOATS] == 5.0f);
    CHECK(out.draw_uniforms[3 * gd::DRAW_UNIFORM_FLOATS] == 7.0f);
}

TEST_CASE("grids3d: the scene draws a volume in view, after a depth pass") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.15;
    view.lat = 59.9;
    view.height = 20000.0;
    view.heading = 0.0;
    view.tilt = 45.0;
    scene.apply_view_state(view);
    scene.grids3d.set("cloud", small_volume());

    auto volume_draws = [](const gd::Frame& frame) {
        std::vector<std::pair<gd::DrawCommand, std::vector<float>>> out;
        const gd::RenderPass& screen = frame.passes.back();
        for (const gd::DepthSlice& slice : screen.slices) {
            for (std::size_t i = 0; i < slice.draws.size(); ++i) {
                if (slice.draws[i].pipeline == gd::PIPELINE_VOLUME) {
                    const auto first = slice.draw_uniforms.begin() +
                                       static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
                    out.push_back({slice.draws[i],
                                   std::vector<float>(first, first + gd::DRAW_UNIFORM_FLOATS)});
                }
            }
        }
        return out;
    };

    gd::Frame frame = scene.render(device);
    const auto& entry = scene.grids3d.entries.at("cloud");
    REQUIRE(entry.texture != 0);
    CHECK(device.textures_3d.at(entry.texture) == std::array<int, 3>{4, 3, 3});
    CHECK(device.textures.at(entry.table) == std::pair{g3::TABLE_WIDTH, g3::TABLE_ROWS});
    const auto drawn = volume_draws(frame);
    REQUIRE_FALSE(drawn.empty());
    // A depth pass for each slice before the screen's, into the targets the draws read
    const std::size_t slices = frame.passes.back().slices.size();
    REQUIRE(frame.passes.size() == slices + 1);
    for (std::size_t k = 0; k < slices; ++k) {
        CHECK(device.depth_targets.contains(frame.passes[k].target));
        CHECK(device.textures.at(frame.passes[k].target) == std::pair{800, 600});
    }
    for (const auto& [draw, row] : drawn) {
        CHECK(draw.texture == entry.texture);
        CHECK(draw.table_texture == entry.table);
        CHECK(device.depth_targets.contains(draw.depth_texture));
        CHECK(row[44] == 1.0f); // it reads the depth target
        CHECK(row[45] == static_cast<float>(g3::MAX_STEPS));
        CHECK(row[32] == 4.0f);
        CHECK(row[33] == 3.0f);
        CHECK(row[34] == 3.0f);
        CHECK(row[0] >= -1.0f);
        CHECK(row[2] <= 1.0f);
        CHECK(row[0] < row[2]);
    }

    SUBCASE("a larger view: the targets are made again") {
        const int old = frame.passes[0].target;
        scene.resize(1000, 700, 1.0);
        frame = scene.render(device);
        CHECK_FALSE(device.textures.contains(old));
        CHECK(device.textures.at(frame.passes[0].target) == std::pair{1000, 700});
    }
    SUBCASE("without depth targets the rays stop at nothing") {
        gd::RecordingDevice plain;
        plain.caps.depth_targets = false;
        scene.gpu_lost();
        frame = scene.render(plain);
        CHECK(frame.passes.size() == 1);
        for (const auto& [draw, row] : volume_draws(frame)) {
            CHECK(draw.depth_texture == 0);
            CHECK(row[44] == 0.0f);
        }
        CHECK_FALSE(volume_draws(frame).empty());
    }
    SUBCASE("drawn on the CPU: fewer steps") {
        gd::RecordingDevice software;
        software.caps.device_type = "software";
        scene.gpu_lost();
        frame = scene.render(software);
        for (const auto& [draw, row] : volume_draws(frame)) {
            CHECK(row[45] == static_cast<float>(g3::MAX_STEPS_SOFTWARE));
        }
        CHECK_FALSE(volume_draws(frame).empty());
    }
    SUBCASE("removed: its textures and the depth targets are given back") {
        const int texture = entry.texture;
        scene.grids3d.remove("cloud");
        frame = scene.render(device);
        CHECK(frame.passes.size() == 1);
        CHECK_FALSE(device.textures.contains(texture));
        CHECK(device.depth_targets.empty());
        CHECK(volume_draws(frame).empty());
    }
    SUBCASE("looking away: no draw and no depth pass") {
        view.heading = 180.0;
        view.lat = 59.7;
        scene.apply_view_state(view);
        frame = scene.render(device);
        CHECK(volume_draws(frame).empty());
        CHECK(frame.passes.size() == 1);
    }
}
