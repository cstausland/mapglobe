// 3D grids seen as clouds (globe_grids3d, globe_objects' Grid3DItem): the texels and the
// table, the layers, a radar's beams, the frames' cells, the box round a volume, the draw
// row, the camera's depth pass, the volumes' textures, and the scene with a 3D grid in it.

#include <doctest/doctest.h>

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gg = mapglobe::globe_grids;
namespace g3 = mapglobe::globe_grids3d;
namespace gl = mapglobe::globe_lines;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
using mapglobe::Mat4;
using mapglobe::Vec3;

namespace {

constexpr float NONE = std::numeric_limits<float>::quiet_NaN();

/// 4 x 3 cells and three layers at 100, 200 and 400 m over southern Norway.
g3::Volume small_volume() {
    g3::Volume v;
    v.frame = gg::LonLatFrame{10.0, 60.0, 0.1, 0.05};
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

/// small_volume as an object.
go::Grid3DItem small_item() {
    const g3::Volume v = small_volume();
    go::Grid3DItem item;
    item.frame = v.frame;
    item.cols = v.cols;
    item.rows = v.rows;
    item.heights = v.heights;
    item.levels = v.levels;
    item.colours = {"#330000ff", "#ccff0000"};
    item.below_colour = "#8000ff00";
    return item;
}

/// A volume in a frame ("lonlat", "local" or "polar") near 10.3 E, 60.1 N, drawn 25 m higher
/// and twice as high, every level 0.5: 6 columns, 5 rows (a radar: 360 rays) and 4 layers.
g3::Volume framed(const std::string& kind) {
    g3::Volume v;
    v.cols = 6;
    v.rows = 5;
    if (kind == "polar") {
        v.frame = gg::PolarFrame{10.3, 60.1, 500.0, 1000.0, 0.5, 1.0};
        v.rows = 360;
        v.elevations = {0.5, 1.5, 3.0, 6.0};
        v.beam_width = 1.0;
        v.antenna = 300.0;
    } else {
        if (kind == "local") {
            v.frame = gg::LocalFrame{10.3, 60.1, 30.0, 1.0, -2500.0, -2000.0, 1000.0, 1000.0};
        } else {
            v.frame = gg::LonLatFrame{10.0, 60.0, 0.1, 0.05};
        }
        v.heights = {100.0, 200.0, 400.0, 800.0};
    }
    v.height_offset = 25.0;
    v.height_scale = 2.0;
    v.levels.assign(static_cast<std::size_t>(v.cols) * v.rows * v.layers(), 0.5f);
    v.colours = {{1.0, 0.0, 0.0, 0.5}};
    return v;
}

/// A texel's level as the shader reads it: red and green, over blue.
double decoded(double red, double green, double blue) {
    return 2.0 * (256.0 * red + green) / (257.0 * blue) - 1.0;
}

/// The volume draws of a frame's screen pass, and their rows.
std::vector<std::pair<gd::DrawCommand, std::vector<float>>> volume_draws(const gd::Frame& frame) {
    std::vector<std::pair<gd::DrawCommand, std::vector<float>>> out;
    const gd::RenderPass& screen = frame.passes.back();
    for (const gd::DepthSlice& slice : screen.slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            if (slice.draws[i].pipeline == gd::PIPELINE_VOLUME) {
                const auto first = slice.draw_uniforms.begin() +
                                   static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
                out.push_back(
                    {slice.draws[i], std::vector<float>(first, first + gd::DRAW_UNIFORM_FLOATS)});
            }
        }
    }
    return out;
}

} // namespace

TEST_CASE("grids3d: levels as 16 bits, times the coverage") {
    CHECK(g3::level_bits(-1.0f) == 0);
    CHECK(g3::level_bits(1.0f) == 65535);
    CHECK(g3::level_bits(0.0f) == 32768);
    CHECK(g3::level_bits(-3.0f) == 0); // clamped
    CHECK(g3::level_bits(2.0f) == 65535);

    const g3::Volume v = small_volume();
    CHECK(g3::texture_size(v) == std::array<int, 3>{4, 3, 3});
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

TEST_CASE("grids3d: a frame that closes round has its seam's cells again at the other end") {
    // Four columns of 90 degrees: all the way round; each cell's level from its place
    g3::Volume v = small_volume();
    v.frame = gg::LonLatFrame{-135.0, 60.0, 90.0, 0.05};
    for (std::size_t i = 0; i < v.levels.size(); ++i) {
        v.levels[i] = -1.0f + 0.05f * static_cast<float>(i);
    }
    const g3::Layout columns = g3::layout(v);
    REQUIRE(columns.wrap == 1);
    CHECK(g3::texture_size(v, 1) == std::array<int, 3>{6, 3, 3});
    CHECK(g3::texture_size(v, 2) == std::array<int, 3>{4, 5, 3});
    const auto bits_at = [](const std::vector<std::uint8_t>& t, int width, int height, int x, int y,
                            int layer) {
        const std::size_t i =
            ((static_cast<std::size_t>(layer) * height + y) * width + static_cast<std::size_t>(x)) *
            4;
        return 256 * t[i] + t[i + 1];
    };
    const auto bits_of = [&](int col, int row, int layer) {
        return static_cast<int>(
            g3::level_bits(v.levels[(static_cast<std::size_t>(layer) * 3 + row) * 4 + col]));
    };
    const std::vector<std::uint8_t> padded = g3::texels(v, 1);
    REQUIRE(padded.size() == 6 * 3 * 3 * 4);
    for (int layer = 0; layer < 3; ++layer) {
        for (int row = 0; row < 3; ++row) {
            CHECK(bits_at(padded, 6, 3, 0, row, layer) == bits_of(3, row, layer)); // the last
            for (int col = 0; col < 4; ++col) {
                CHECK(bits_at(padded, 6, 3, col + 1, row, layer) == bits_of(col, row, layer));
            }
            CHECK(bits_at(padded, 6, 3, 5, row, layer) == bits_of(0, row, layer)); // the first
        }
    }
    // Rows that close round: a radar's rays
    const std::vector<std::uint8_t> rows = g3::texels(v, 2);
    REQUIRE(rows.size() == 4 * 5 * 3 * 4);
    for (int col = 0; col < 4; ++col) {
        CHECK(bits_at(rows, 4, 5, col, 0, 1) == bits_of(col, 2, 1));
        CHECK(bits_at(rows, 4, 5, col, 2, 1) == bits_of(col, 1, 1));
        CHECK(bits_at(rows, 4, 5, col, 4, 1) == bits_of(col, 0, 1));
    }
}

TEST_CASE("grids3d: layers between their heights, beyond them as the ends, and the table") {
    const g3::Volume v = small_volume();
    const auto [lo, hi] = g3::vertical_range(v);
    CHECK(lo == 50.0);
    CHECK(hi == 500.0);
    CHECK(g3::layer_at(v, 100.0) == 0.0);
    CHECK(g3::layer_at(v, 150.0) == 0.5);
    CHECK(g3::layer_at(v, 300.0) == 1.5);
    CHECK(g3::layer_at(v, 400.0) == 2.0);
    CHECK(g3::layer_at(v, 50.0) == -0.5);
    CHECK(g3::layer_at(v, 500.0) == 2.5);
    CHECK(g3::layer_at(v, 0.0) == doctest::Approx(-1.0));
    CHECK(g3::layer_at(v, 600.0) == doctest::Approx(3.0));
    for (const double layer : {-1.5, -0.5, 0.25, 1.0, 1.75, 2.5, 4.0}) {
        CHECK(g3::layer_at(v, g3::vertical_at(v, layer)) == doctest::Approx(layer));
    }

    // A radar's sweeps reach half the beam width beyond the lowest and the highest
    g3::Volume radar = framed("polar");
    radar.elevations = {0.5, 1.5, 4.5};
    radar.levels.resize(static_cast<std::size_t>(radar.cols) * radar.rows * 3);
    const auto [low, high] = g3::vertical_range(radar);
    CHECK(low == 0.0);
    CHECK(high == 5.0);
    CHECK(g3::layer_at(radar, 0.0) == -0.5);
    CHECK(g3::layer_at(radar, 3.0) == 1.5);
    CHECK(g3::layer_at(radar, 5.0) == 2.5);
    CHECK(g3::layer_at(radar, 6.0) == doctest::Approx(3.5));
    CHECK(g3::vertical_at(radar, 2.0) == 4.5);

    const g3::Layout l = g3::layout(v);
    CHECK(l.raster.kind == gg::RASTER_NONE);
    REQUIRE(g3::table_rows(l.raster) == g3::RASTER_ROW);
    const std::vector<std::uint8_t> t = g3::table(v, l.raster);
    REQUIRE(t.size() == static_cast<std::size_t>(g3::TABLE_WIDTH) * g3::RASTER_ROW * 4);
    // Row 0: the colours, the below colour after them
    CHECK(t[0] == 0);
    CHECK(t[2] == 255);
    CHECK(t[3] == 51);
    CHECK(t[4] == 255);
    CHECK(t[7] == 204);
    CHECK(t[9] == 255);
    CHECK(t[11] == 128);
    // Row 1: the layer at heights from the bottom to the top, as 16 bits of (layer + 0.5) / 3
    auto entry = [&](int i) {
        const std::size_t at = (static_cast<std::size_t>(g3::TABLE_WIDTH) + i) * 4;
        return (256.0 * t[at] + t[at + 1]) / 65535.0 * 3.0 - 0.5;
    };
    CHECK(entry(0) == -0.5);
    CHECK(entry(g3::TABLE_WIDTH - 1) == 2.5);
    for (const int i : {1, 700, 1000, 2000}) {
        const double h = lo + (hi - lo) * i / (g3::TABLE_WIDTH - 1);
        CHECK(std::abs(entry(i) - g3::layer_at(v, h)) <= 3.0 / 65535.0);
    }
}

TEST_CASE("grids3d: a local or polar frame's raster in the table") {
    for (const char* kind : {"local", "polar"}) {
        CAPTURE(kind);
        const g3::Volume v = framed(kind);
        const g3::Layout l = g3::layout(v);
        CHECK(l.kind == (std::string(kind) == "local" ? g3::FRAME_LOCAL : g3::FRAME_POLAR));
        CHECK(l.raster.kind ==
              (std::string(kind) == "local" ? gg::RASTER_CELLS : gg::RASTER_POLAR));
        REQUIRE(l.raster.width == gg::RASTER_POINTS);
        const int rows = g3::table_rows(l.raster);
        const std::size_t words = 2 * l.raster.values.size();
        CHECK(rows ==
              g3::RASTER_ROW + static_cast<int>((words + g3::TABLE_WIDTH - 1) / g3::TABLE_WIDTH));
        const std::vector<std::uint8_t> t = g3::table(v, l.raster);
        REQUIRE(t.size() == static_cast<std::size_t>(g3::TABLE_WIDTH) * rows * 4);
        auto word = [&](std::size_t i) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, t.data() + (g3::TABLE_WIDTH * g3::RASTER_ROW + i) * 4, 4);
            return bits;
        };
        for (const std::size_t p :
             {std::size_t{0}, l.raster.values.size() / 2, l.raster.values.size() - 1}) {
            for (std::size_t k = 0; k < 2; ++k) {
                const float value = l.raster.values[p][k];
                CHECK(word(2 * p + k) ==
                      (std::isnan(value) ? 0xffffffffu : std::bit_cast<std::uint32_t>(value)));
            }
        }
    }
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
    // Without its levels: how many it has
    g3::Volume none = v;
    none.levels.clear();
    CHECK_NOTHROW(g3::check(none, 36));
    CHECK_THROWS_AS(g3::check(none, 35), std::invalid_argument);
    g3::Volume flat = v;
    flat.frame = gg::LonLatFrame{10.0, 60.0, 0.1, 0.0};
    refused(flat);
    g3::Volume corners = v;
    corners.frame = gg::CornerFrame{std::vector<double>(20, 10.0), std::vector<double>(20, 60.0)};
    refused(corners);
    g3::Volume no_colours = v;
    no_colours.colours.clear();
    refused(no_colours);
    g3::Volume clear = v;
    clear.opacity_distance = 0.0;
    refused(clear);
    g3::Volume squashed = v;
    squashed.height_scale = 0.0;
    refused(squashed);
    g3::Volume wide = v;
    wide.cols = g3::MAX_CELLS_ALONG + 1;
    wide.levels.resize(static_cast<std::size_t>(wide.cols) * 9);
    refused(wide);

    const g3::Volume radar = framed("polar");
    CHECK_NOTHROW(g3::check(radar));
    g3::Volume no_sweeps = radar;
    no_sweeps.elevations.clear();
    refused(no_sweeps);
    g3::Volume one_sweep = radar;
    one_sweep.elevations = {0.5};
    one_sweep.levels.resize(static_cast<std::size_t>(radar.cols) * radar.rows);
    CHECK_NOTHROW(g3::check(one_sweep));
    g3::Volume no_beam = radar;
    no_beam.beam_width = 0.0;
    refused(no_beam);
    g3::Volume past_the_zenith = radar;
    past_the_zenith.elevations = {0.5, 1.5, 3.0, 89.8};
    refused(past_the_zenith);
    g3::Volume nowhere = radar;
    nowhere.antenna = std::numeric_limits<double>::quiet_NaN();
    refused(nowhere);
}

TEST_CASE("grids3d: a radar's beams on the 4/3 Earth") {
    const double ka = g3::RADAR_K * g3::RADAR_EARTH_RADIUS;
    // Level: the beam rises above the Earth that falls away, by r^2 / 2ka near the radar
    const auto level = g3::beam_point(100000.0, 0.0);
    CHECK(level[1] == doctest::Approx(1e10 / (2.0 * ka)).epsilon(1e-3));
    CHECK(level[0] == doctest::Approx(100000.0).epsilon(1e-3));
    const auto up = g3::beam_point(5000.0, 90.0);
    CHECK(std::abs(up[0]) < 1e-6);
    CHECK(up[1] == doctest::Approx(5000.0));
    for (const double range : {100.0, 20000.0, 250000.0}) {
        for (const double elevation : {-1.0, 0.0, 0.5, 10.0, 60.0}) {
            CAPTURE(range);
            CAPTURE(elevation);
            const auto [s, h] = g3::beam_point(range, elevation);
            const auto [back_range, back_elevation] = g3::beam_at(s, h);
            CHECK(back_range == doctest::Approx(range).epsilon(1e-9));
            CHECK(std::abs(back_elevation - elevation) < 1e-9);
        }
    }
}

TEST_CASE("grids3d: a cell's point and the cell at a point, in each frame") {
    for (const char* kind : {"lonlat", "local", "polar"}) {
        CAPTURE(kind);
        const g3::Volume v = framed(kind);
        const bool polar = std::string(kind) == "polar";
        // (not a radar's centre, where its rays meet, nor the seam between its last ray and
        // its first, which comes back as either)
        const std::vector<Vec3> cells = {{2.3, 1.7, 1.25},
                                         {0.0, 0.0, 0.0},
                                         {5.5, 4.5, 3.5},
                                         {-0.4, -0.4, -0.5},
                                         {3.0, polar ? 359.2 : 2.0, 2.9},
                                         {1.5, polar ? 180.0 : 3.0, -0.25}};
        for (const Vec3& c : cells) {
            CAPTURE(c.x);
            CAPTURE(c.y);
            CAPTURE(c.z);
            const gm::Geodetic g = gm::point_to_geodetic(g3::cell_point(v, c.x, c.y, c.z));
            const Vec3 back = g3::cell_position(v, g.lon, g.lat, g.height);
            CHECK(back.x == doctest::Approx(c.x).epsilon(1e-6).scale(1.0));
            CHECK(back.y == doctest::Approx(c.y).epsilon(1e-6).scale(1.0));
            CHECK(back.z == doctest::Approx(c.z).epsilon(1e-6).scale(1.0));
        }
    }
    // Heights drawn: offset and scaled
    const g3::Volume v = framed("lonlat");
    const gm::Geodetic g = gm::point_to_geodetic(g3::cell_point(v, 1.0, 1.0, 1.0));
    CHECK(g.height == doctest::Approx(25.0 + 2.0 * 200.0));
    // A radar's: the beam's, from the antenna
    const g3::Volume radar = framed("polar");
    const auto [s, h] = g3::beam_point(500.0 + 3.0 * 1000.0, 3.0);
    const gm::Geodetic r = gm::point_to_geodetic(g3::cell_point(radar, 3.0, 0.0, 2.0));
    CHECK(r.height == doctest::Approx(25.0 + 2.0 * (300.0 + h)));
    CHECK(gl::wgs84_inverse(10.3, 60.1, r.lon, r.lat).distance == doctest::Approx(s).epsilon(1e-6));
}

TEST_CASE("grids3d: the box holds the cells that have values") {
    for (const char* kind : {"lonlat", "local", "polar"}) {
        CAPTURE(kind);
        g3::Volume v = framed(kind);
        const int first_row = std::string(kind) == "polar" ? 350 : 1;
        // Values only in columns 1 to 4, rows from first_row, layers 1 and 2
        std::size_t at = 0;
        for (int layer = 0; layer < v.layers(); ++layer) {
            for (int row = 0; row < v.rows; ++row) {
                for (int col = 0; col < v.cols; ++col) {
                    const bool in = col >= 1 && col <= 4 && row >= first_row &&
                                    row <= first_row + 2 && layer >= 1 && layer <= 2;
                    v.levels[at++] = in ? 0.5f : NONE;
                }
            }
        }
        const auto cells = g3::cells_with_values(v);
        REQUIRE(cells.has_value());
        CHECK((*cells)[0] == std::array<int, 3>{1, first_row, 1});
        CHECK((*cells)[1] == std::array<int, 3>{4, first_row + 2, 2});
        const std::optional<g3::Bounds> box = g3::bounds(v);
        REQUIRE(box.has_value());
        for (double fx = 0.5; fx <= 4.5; fx += 0.5) {
            for (double fy = first_row - 0.5; fy <= first_row + 2.5; fy += 0.5) {
                for (double fz = 0.5; fz <= 2.5; fz += 0.25) {
                    const Vec3 q = box->axes * (g3::cell_point(v, fx, fy, fz) - box->centre);
                    for (int k = 0; k < 3; ++k) {
                        CHECK(std::abs(q[k]) <= box->half[k]);
                    }
                }
            }
        }
        std::fill(v.levels.begin(), v.levels.end(), NONE);
        CHECK_FALSE(g3::cells_with_values(v).has_value());
        CHECK_FALSE(g3::bounds(v).has_value());
    }

    // Wide, north to south, and its cells' sizes
    g3::Volume v = small_volume();
    v.frame = gg::LonLatFrame{5.0, 70.0, 1.0, -0.5};
    v.cols = 20;
    v.rows = 30;
    v.heights = {1000.0, 5000.0, 9000.0};
    v.levels.assign(20 * 30 * 3, 0.5f);
    const std::optional<g3::Bounds> box = g3::bounds(v);
    REQUIRE(box.has_value());
    for (double fx : {0.0, 0.3, 0.5, 1.0}) {
        for (double fy : {0.0, 0.5, 0.7, 1.0}) {
            for (double h : {-1000.0, 1000.0, 11000.0}) {
                const double lon = 4.5 + 20.0 * fx;
                const double lat = 70.25 - 15.0 * fy;
                const Vec3 q = box->axes * (gm::geodetic_point(lon, lat, h) - box->centre);
                for (int k = 0; k < 3; ++k) {
                    CHECK(std::abs(q[k]) <= box->half[k]);
                }
            }
        }
    }
    CHECK(box->cell.z == 4000.0);
    CHECK(box->cell.y == doctest::Approx(0.5 * 3.14159265 / 180.0 * 6378137.0));
    CHECK(g3::corners(*box).size() == 8);
}

TEST_CASE("grids3d: the frames' layouts and their draw rows") {
    const gd::DepthSlice slice(1.0, 1e7, 1.0, 1e7, Mat4::identity(), {0.0, 1.0}, true);
    const gd::DeviceCapabilities caps;
    const std::array<double, 4> rect = {-1.0, -1.0, 1.0, 1.0};
    const auto row_of = [&](const g3::Volume& v) {
        const g3::Layout l = g3::layout(v);
        const std::optional<g3::Bounds> box = g3::bounds(v);
        REQUIRE(box.has_value());
        return g3::volume_row(v, l, *box, box->centre + Vec3{0.0, 0.0, 1e5}, slice, rect, caps,
                              false);
    };

    // Lon/lat: the columns in a turn, from the middle column's longitude
    const g3::Volume small = small_volume();
    const g3::Layout lonlat = g3::layout(small);
    CHECK(lonlat.kind == g3::FRAME_LONLAT);
    CHECK(lonlat.wrap == 0);
    CHECK(lonlat.middle == doctest::Approx(10.15));
    CHECK(lonlat.turn == doctest::Approx(3600.0));
    gd::Row row = row_of(small);
    CHECK(row[4 + 3] == g3::FRAME_LONLAT);
    CHECK(row[8 + 3] == 0.0);
    CHECK(row[32] == 4.0);
    CHECK(row[33] == 3.0);
    CHECK(row[34] == 3.0);
    CHECK(row[35] == 1.0);
    CHECK(row[36] == 50.0);
    CHECK(row[37] == 500.0);
    CHECK(row[38] == 2.0);
    CHECK(row[44] == 0.0); // no depth target
    CHECK(row[47] == doctest::Approx(3600.0));
    CHECK(row[48] == 0.0);
    CHECK(row[49] == 1.0);
    CHECK(row[51] == g3::RASTER_ROW);
    CHECK(row[60] == doctest::Approx(1.5 - 1800.0));
    CHECK(row[61] == doctest::Approx(0.01));  // a layer in 100 m below
    CHECK(row[62] == doctest::Approx(0.005)); // and in 200 m above

    // All the way round: the seam half a column before the first
    g3::Volume round = small_volume();
    round.frame = gg::LonLatFrame{-135.0, 60.0, 90.0, 0.05};
    CHECK(g3::layout(round).wrap == 1);
    row = row_of(round);
    CHECK(row[8 + 3] == 1.0);
    CHECK(row[47] == doctest::Approx(4.0));
    CHECK(row[60] == doctest::Approx(-0.5));

    // Local: its raster
    const g3::Volume local = framed("local");
    row = row_of(local);
    CHECK(row[4 + 3] == g3::FRAME_LOCAL);
    CHECK(row[47] == 0.0);
    CHECK(row[51] == g3::table_rows(g3::layout(local).raster));
    CHECK(row[56] == gg::RASTER_POINTS);
    CHECK(row[58] == g3::RASTER_ROW);

    // A radar all the way round: its rays close round, from half a ray before the first
    const g3::Volume radar = framed("polar");
    const g3::Layout polar = g3::layout(radar);
    CHECK(polar.kind == g3::FRAME_POLAR);
    CHECK(polar.wrap == 2);
    CHECK(polar.azimuth_start == doctest::Approx(0.5));
    row = row_of(radar);
    CHECK(row[8 + 3] == 2.0);
    CHECK(row[28] == 500.0);
    CHECK(row[29] == 1000.0);
    CHECK(row[30] == 0.5);
    CHECK(row[31] == 1.0);
    CHECK(row[36] == 0.0);
    CHECK(row[37] == 6.5);
    CHECK(row[46] == doctest::Approx(0.5));
    CHECK(row[47] == doctest::Approx(360.0));
    CHECK(row[48] == 25.0);
    CHECK(row[49] == 2.0);
    CHECK(row[50] == 300.0);
    CHECK(row[60] == doctest::Approx(-0.5));
    CHECK(row[61] == doctest::Approx(1.0)); // a sweep in half the beam width
    CHECK(row[62] == doctest::Approx(1.0));
    // A sector does not close round
    g3::Volume sector = radar;
    sector.rows = 90;
    sector.levels.resize(static_cast<std::size_t>(sector.cols) * 90 * sector.layers());
    CHECK(g3::layout(sector).wrap == 0);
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

TEST_CASE("grids3d: a volume set again keeps its 3D texture for the same levels") {
    g3::VolumeSet set;
    gd::RecordingDevice device;
    set.set("cloud", small_volume());
    set.upload(device);
    const int texture = set.entries.at("cloud").texture;
    const int table = set.entries.at("cloud").table;
    REQUIRE(texture != 0);
    REQUIRE(table != 0);
    CHECK(device.textures_3d.at(texture) == std::array<int, 3>{4, 3, 3});
    CHECK(device.textures.at(table) == std::pair{g3::TABLE_WIDTH, g3::RASTER_ROW});
    set.set_visible("cloud", false);

    // Drawn higher, the same levels: a new table only
    g3::Volume higher = small_volume();
    higher.height_offset = 100.0;
    set.set("cloud", higher);
    CHECK(set.entries.at("cloud").texture == texture);
    CHECK(set.entries.at("cloud").table == 0);
    CHECK_FALSE(set.entries.at("cloud").visible);
    set.upload(device);
    CHECK(device.textures_3d.contains(texture));
    CHECK_FALSE(device.textures.contains(table));
    CHECK(set.entries.at("cloud").table != 0);
    CHECK(set.entries.at("cloud").volume.height_offset == 100.0);

    // Other levels: a new texture
    g3::Volume other = higher;
    other.levels[0] = 0.25f;
    set.set("cloud", other);
    set.upload(device);
    CHECK_FALSE(device.textures_3d.contains(texture));
    const int other_texture = set.entries.at("cloud").texture;
    CHECK(other_texture != texture);

    // The same levels all the way round: padded at the seam
    g3::Volume round = other;
    round.frame = gg::LonLatFrame{-135.0, 60.0, 90.0, 0.05};
    set.set("cloud", round);
    set.upload(device);
    CHECK_FALSE(device.textures_3d.contains(other_texture));
    CHECK(device.textures_3d.at(set.entries.at("cloud").texture) == std::array<int, 3>{6, 3, 3});

    // Refused: nothing changes
    g3::Volume bad = round;
    bad.levels.pop_back();
    CHECK_THROWS_AS(set.set("cloud", bad), std::invalid_argument);
    CHECK(set.entries.at("cloud").volume.levels.size() == 36);

    set.remove("cloud");
    set.upload(device);
    CHECK(device.textures.empty());
    CHECK(set.empty());
}

TEST_CASE("grids3d: a 3D grid as an object") {
    const go::Grid3DItem item = small_item();
    CHECK_NOTHROW(go::validate(item));
    CHECK(go::build_parts(item, "cloud").empty());
    CHECK(go::map_outline(item).size() == 1); // its footprint (below)
    CHECK(go::follows_sea(item));
    CHECK_FALSE(go::follows_ground(item));
    const g3::Volume v = go::volume_of(item);
    CHECK(v.levels.size() == 36);
    CHECK(v.colours.size() == 2);
    CHECK(v.colours[1][0] == doctest::Approx(1.0));
    CHECK(v.colours[1][3] == doctest::Approx(0.8));
    CHECK(v.below[1] == doctest::Approx(1.0));
    CHECK(v.below[3] == doctest::Approx(128.0 / 255.0));
    CHECK(v.height_offset == 0.0);
    CHECK(v.height_scale == 1.0);

    auto refused = [](go::Grid3DItem bad) {
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        CHECK_THROWS_AS(go::volume_of(bad), std::invalid_argument);
    };
    go::Grid3DItem colour = item;
    colour.colours = {"red"};
    refused(colour);
    go::Grid3DItem no_colours = item;
    no_colours.colours.clear();
    refused(no_colours);
    go::Grid3DItem below = item;
    below.below_colour = "#12";
    refused(below);
    go::Grid3DItem mode = item;
    mode.altitude_mode = "relative";
    refused(mode);
    go::Grid3DItem short_levels = item;
    short_levels.levels.pop_back();
    refused(short_levels);
    go::Grid3DItem falling = item;
    falling.heights = {100.0, 50.0, 400.0};
    refused(falling);
    go::Grid3DItem corners = item;
    corners.frame = gg::CornerFrame{std::vector<double>(20, 10.0), std::vector<double>(20, 60.0)};
    refused(corners);
    go::Grid3DItem radar = item;
    radar.frame = gg::PolarFrame{10.3, 60.1, 500.0, 1000.0, 0.5, 90.0};
    radar.elevations = {0.5, 1.5, 3.0};
    refused(radar); // heights too
    radar.heights.clear();
    CHECK_NOTHROW(go::validate(radar));
    go::Grid3DItem elevations = item;
    elevations.elevations = {0.5};
    refused(elevations); // elevations without a radar
    radar.beam_width = -1.0;
    refused(radar);

    // Heights above the ellipsoid: as they are without terrain
    go::Grid3DItem ellipsoid = item;
    ellipsoid.altitude_mode = "ellipsoid";
    CHECK(go::volume_of(ellipsoid).height_offset == 0.0);
    // Exaggerated: volume_of draws it so, with the scene's store's factor
    CHECK(std::get<go::Grid3DItem>(go::scaled(item, 3.0)).heights == item.heights);
}

TEST_CASE("grids3d: the scene draws a 3D grid in view, after a depth pass") {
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
    scene.add_object(small_item(), "cloud");
    REQUIRE(scene.grids3d.entries.contains("cloud"));

    gd::Frame frame = scene.render(device);
    const auto& entry = scene.grids3d.entries.at("cloud");
    REQUIRE(entry.texture != 0);
    CHECK(device.textures_3d.at(entry.texture) == std::array<int, 3>{4, 3, 3});
    CHECK(device.textures.at(entry.table) == std::pair{g3::TABLE_WIDTH, g3::RASTER_ROW});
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
    SUBCASE("without 3D textures: not drawn") {
        gd::RecordingDevice flat;
        flat.caps.textures_3d = false;
        scene.gpu_lost();
        frame = scene.render(flat);
        CHECK(volume_draws(frame).empty());
        CHECK(frame.passes.size() == 1);
        CHECK(flat.depth_targets.empty());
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
    SUBCASE("hidden: no draw and no depth pass, until shown again") {
        scene.set_object_visible("cloud", false);
        frame = scene.render(device);
        CHECK(volume_draws(frame).empty());
        CHECK(frame.passes.size() == 1);
        // Added again, still hidden
        scene.add_object(small_item(), "cloud");
        frame = scene.render(device);
        CHECK(volume_draws(frame).empty());
        scene.set_object_visible("cloud", true);
        frame = scene.render(device);
        CHECK_FALSE(volume_draws(frame).empty());
    }
    SUBCASE("added again with the same levels: the same texture") {
        const int texture = entry.texture;
        go::Grid3DItem again = small_item();
        again.colours = {"#ff00ff00"};
        scene.add_object(again, "cloud");
        frame = scene.render(device);
        CHECK(scene.grids3d.entries.at("cloud").texture == texture);
        CHECK(scene.grids3d.entries.at("cloud").volume.colours.size() == 1);
    }
    SUBCASE("refused: the old one stays") {
        go::Grid3DItem bad = small_item();
        bad.levels.pop_back();
        CHECK_THROWS_AS(scene.add_object(bad, "cloud"), std::invalid_argument);
        CHECK(scene.grids3d.entries.at("cloud").volume.levels.size() == 36);
        CHECK(scene.objects.contains("cloud"));
    }
    SUBCASE("removed, or another object in its place: its textures and the depth targets "
            "are given back") {
        const int texture = entry.texture;
        SUBCASE("removed") {
            scene.remove_object_id("cloud");
            CHECK_FALSE(scene.objects.contains("cloud"));
        }
        SUBCASE("replaced") {
            go::PointSetItem point;
            point.points = {{10.15, 60.0, 0.0}};
            scene.add_object(point, "cloud");
            CHECK(scene.objects.contains("cloud"));
        }
        CHECK_FALSE(scene.grids3d.entries.contains("cloud"));
        frame = scene.render(device);
        CHECK(frame.passes.size() == 1);
        CHECK_FALSE(device.textures.contains(texture));
        CHECK(device.depth_targets.empty());
        CHECK(volume_draws(frame).empty());
    }
    SUBCASE("exaggerated: drawn twice as high") {
        scene.set_vertical_exaggeration(2.0);
        CHECK(scene.grids3d.entries.at("cloud").volume.height_scale == 2.0);
        CHECK(scene.grids3d.entries.at("cloud").volume.height_offset == 0.0);
        scene.set_vertical_exaggeration(1.0);
        CHECK(scene.grids3d.entries.at("cloud").volume.height_scale == 1.0);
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

TEST_CASE("grids3d: volumes are drawn far to near, whatever their ids") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    go::Grid3DItem north = small_item();
    north.frame = gg::LonLatFrame{10.0, 60.3, 0.1, 0.05};
    scene.add_object(north, "a north");
    scene.add_object(small_item(), "b south");
    // The order of the volumes' draws in each slice that has both
    const auto order = [&](double lat, double heading) {
        gs::ViewState view;
        view.lon = 10.15;
        view.lat = lat;
        view.height = 3000.0;
        view.heading = heading;
        view.tilt = 80.0;
        scene.apply_view_state(view);
        const gd::Frame frame = scene.render(device);
        std::vector<std::vector<std::string>> out;
        for (const gd::DepthSlice& slice : frame.passes.back().slices) {
            std::vector<std::string> ids;
            for (const gd::DrawCommand& draw : slice.draws) {
                for (const auto& [id, entry] : scene.grids3d.entries) {
                    if (draw.pipeline == gd::PIPELINE_VOLUME && draw.texture == entry.texture) {
                        ids.push_back(id);
                    }
                }
            }
            if (ids.size() == 2) {
                out.push_back(ids);
            }
        }
        return out;
    };
    // From the south the north one is behind, from the north in front
    const std::vector<std::string> north_first = {"a north", "b south"};
    const std::vector<std::string> south_first = {"b south", "a north"};
    auto slices = order(59.7, 0.0);
    REQUIRE_FALSE(slices.empty());
    for (const auto& ids : slices) {
        CHECK(ids == north_first);
    }
    slices = order(60.6, 180.0);
    REQUIRE_FALSE(slices.empty());
    for (const auto& ids : slices) {
        CHECK(ids == south_first);
    }
}

namespace {

/// A ray straight down onto an ECEF point, from `above` metres over it: origin and direction.
std::pair<Vec3, Vec3> down_onto(Vec3 point, double above) {
    const gm::Geodetic g = gm::point_to_geodetic(point);
    const Vec3 from = gm::geodetic_to_ecef_scalar(g.lon, g.lat, g.height + above);
    return {from, (point - from) / norm(point - from)};
}

} // namespace

TEST_CASE("grids3d: a ray gathers half its opacity in the cell it reaches, in each frame") {
    for (const char* kind : {"lonlat", "local", "polar"}) {
        for (const bool smooth : {false, true}) {
            CAPTURE(kind);
            CAPTURE(smooth);
            g3::Volume v = framed(kind);
            v.smooth = smooth;
            // One cell with a value, its colour opaque within a metre
            const bool polar = std::string(kind) == "polar";
            const int col = 3;
            const int row = polar ? 40 : 2;
            const int layer = 2;
            const long long index = (static_cast<long long>(layer) * v.rows + row) * v.cols + col;
            std::fill(v.levels.begin(), v.levels.end(), NONE);
            v.levels[static_cast<std::size_t>(index)] = 0.5f;
            v.colours = {{1.0, 0.0, 0.0, 1.0}};
            v.opacity_distance = 1.0;
            const g3::Layout layout = g3::layout(v);
            const auto box = g3::bounds(v);
            REQUIRE(box);
            const Vec3 centre = g3::cell_point(v, col, row, layer);
            const auto [from, direction] = down_onto(centre, 30000.0);
            const auto hit = g3::ray_hit(v, layout, *box, from, direction, 1e9);
            REQUIRE(hit);
            CHECK(hit->col == col);
            CHECK(hit->row == row);
            CHECK(hit->layer == layer);
            CHECK(hit->index == index);
            // Above its centre, within the cell (blended: within the next layer's centre)
            const double to_centre = norm(centre - from);
            CHECK(hit->distance < to_centre);
            CHECK(hit->distance > to_centre - (smooth ? 1000.0 : 500.0));
            // Stopped before it, by the ground or an object: nothing
            CHECK_FALSE(g3::ray_hit(v, layout, *box, from, direction, to_centre - 1000.0));
        }
    }
}

TEST_CASE("grids3d: a ray's opacity: its colours, per true metre, and where it goes") {
    g3::Volume v = framed("lonlat"); // 50 m to 1000 m, drawn 25 m higher and twice as high
    v.colours = {{1.0, 0.0, 0.0, 0.5}};
    v.opacity_distance = 500.0; // half opaque in 500 true metres: at 500 m
    const auto hit_height = [](const g3::Volume& volume) -> std::optional<double> {
        const auto box = g3::bounds(volume);
        REQUIRE(box);
        const auto [from, direction] = down_onto(g3::cell_point(volume, 2.0, 2.0, 0.0), 30000.0);
        const auto hit = g3::ray_hit(volume, g3::layout(volume), *box, from, direction, 1e9);
        if (!hit) {
            return std::nullopt;
        }
        return gm::point_to_geodetic(from + direction * hit->distance).height;
    };
    // Steps of half the thinnest layer (100 m): 50 true metres
    const auto twice = hit_height(v);
    REQUIRE(twice);
    CHECK(std::abs(*twice - (25.0 + 2.0 * 500.0)) < 110.0);
    v.height_scale = 1.0;
    const auto once = hit_height(v);
    REQUIRE(once);
    CHECK(std::abs(*once - (25.0 + 500.0)) < 55.0);

    // The level 0.5 takes the second of two colours: nothing where it is clear; and less
    // opacity than half on the way through, nothing
    g3::Volume clear = v;
    clear.colours = {{0.0, 0.0, 1.0, 0.9}, {1.0, 0.0, 0.0, 0.0}};
    CHECK_FALSE(hit_height(clear));
    clear.colours = {{1.0, 0.0, 0.0, 0.0}, {0.0, 0.0, 1.0, 0.9}};
    CHECK(hit_height(clear));
    g3::Volume thin = v;
    thin.opacity_distance = 5000.0;
    CHECK_FALSE(hit_height(thin));
    // Below 0: the below colour, clear by default
    g3::Volume below = v;
    std::fill(below.levels.begin(), below.levels.end(), -0.5f);
    CHECK_FALSE(hit_height(below));
    below.below = {0.0, 1.0, 0.0, 0.5};
    CHECK(hit_height(below));

    // Beside the box: nothing
    const auto box = g3::bounds(v);
    REQUIRE(box);
    const auto [from, direction] = down_onto(g3::cell_point(v, 9.0, 2.0, 0.0), 30000.0);
    CHECK_FALSE(g3::ray_hit(v, g3::layout(v), *box, from, direction, 1e9));
}

TEST_CASE("grids3d: the nearest shown volume is hit") {
    g3::VolumeSet set;
    g3::Volume low = framed("lonlat");
    low.colours = {{1.0, 0.0, 0.0, 1.0}};
    low.opacity_distance = 1.0;
    g3::Volume high = low;
    high.height_offset = 5000.0;
    set.set("low", low);
    set.set("high", high);
    const auto [from, direction] = down_onto(g3::cell_point(low, 2.0, 2.0, 0.0), 30000.0);
    auto found = set.hit(from, direction, 1e9);
    REQUIRE(found);
    CHECK(found->first == "high");
    set.set_visible("high", false);
    found = set.hit(from, direction, 1e9);
    REQUIRE(found);
    CHECK(found->first == "low");
    // Stopped before both
    CHECK_FALSE(set.hit(from, direction, 1000.0));
}

TEST_CASE("grids3d: the footprint, a frame's outer edge or a radar's ground") {
    namespace gol = mapglobe::globe_outlines;
    const auto has = [](const gol::Ring& ring, double lon, double lat) {
        return std::any_of(ring.begin(), ring.end(), [&](const gol::GeoPoint& p) {
            return std::abs(p[0] - lon) < 1e-9 && std::abs(p[1] - lat) < 1e-9;
        });
    };
    // A lon/lat frame's cells' outer edge, closed, on the ground
    const g3::Volume lonlat = framed("lonlat");
    auto rings = g3::footprint(lonlat);
    REQUIRE(rings.size() == 1);
    const gol::Ring& box = rings[0];
    CHECK(box.front() == box.back());
    CHECK(has(box, 9.95, 59.975));
    CHECK(has(box, 10.55, 59.975));
    CHECK(has(box, 10.55, 60.225));
    CHECK(has(box, 9.95, 60.225));
    for (const gol::GeoPoint& p : box) {
        CHECK(p[2] == 0.0);
    }
    // All the way round: the band between its edges, its longitudes on without a jump
    g3::Volume round = lonlat;
    round.frame = gg::LonLatFrame{-179.5, 10.0, 1.0, 1.0};
    round.cols = 360;
    round.levels.assign(static_cast<std::size_t>(round.cols) * round.rows * round.layers(), 0.5f);
    rings = g3::footprint(round);
    REQUIRE(rings.size() == 1);
    double west = 1e9;
    double east = -1e9;
    for (std::size_t i = 0; i < rings[0].size(); ++i) {
        west = std::min(west, rings[0][i][0]);
        east = std::max(east, rings[0][i][0]);
        if (i > 0) {
            CHECK(std::abs(rings[0][i][0] - rings[0][i - 1][0]) <= 1.0);
        }
    }
    CHECK(east - west == doctest::Approx(360.0));

    // A local frame's corners, with its sides between
    const g3::Volume local = framed("local");
    rings = g3::footprint(local);
    REQUIRE(rings.size() == 1);
    CHECK(rings[0].size() >= 33);
    const gg::GridFrame frame(local.frame, local.rows, local.cols);
    for (const auto& [c, r] : std::vector<std::pair<double, double>>{
             {-0.5, -0.5}, {5.5, -0.5}, {5.5, 4.5}, {-0.5, 4.5}}) {
        const auto at = frame.cell_lonlat(c, r);
        CHECK(has(rings[0], at[0], at[1]));
    }

    // A radar: out to where its lowest beam reaches the ground furthest; from its centre
    // (gates from 0), or with a hole where its highest comes down nearest
    g3::Volume radar = framed("polar"); // gates from 0 to 6 km, sweeps from 0 to 6.5 degrees
    const auto distance = [&](const gol::GeoPoint& p) {
        return gl::wgs84_inverse(10.3, 60.1, p[0], p[1]).distance;
    };
    const double outer = g3::beam_point(6000.0, 0.0)[0];
    rings = g3::footprint(radar);
    REQUIRE(rings.size() == 1);
    CHECK(distance(rings[0][3]) == doctest::Approx(outer).epsilon(1e-6));
    radar.frame = gg::PolarFrame{10.3, 60.1, 2500.0, 1000.0, 0.5, 1.0};
    rings = g3::footprint(radar);
    REQUIRE(rings.size() == 2);
    CHECK(distance(rings[0][3]) == doctest::Approx(g3::beam_point(8000.0, 0.0)[0]).epsilon(1e-6));
    CHECK(distance(rings[1][3]) == doctest::Approx(g3::beam_point(2000.0, 6.5)[0]).epsilon(1e-6));
    // Fewer rays than a turn: a sector, from the first ray's edge clockwise to the last's
    radar.rows = 90;
    radar.levels.resize(static_cast<std::size_t>(radar.cols) * radar.rows * radar.layers());
    rings = g3::footprint(radar);
    REQUIRE(rings.size() == 1);
    CHECK(rings[0] == gol::sector(10.3, 60.1, g3::beam_point(8000.0, 0.0)[0], 0.0, 90.0,
                                  g3::beam_point(2000.0, 6.5)[0]));

    // An item's outline on a 2D map is its footprint
    CHECK(go::map_outline(small_item()) == g3::footprint(small_volume()));
}

TEST_CASE("grids3d: the scene picks a 3D grid where it gathers half its opacity") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    // Straight down onto the middle of cell (1, 1)
    gs::ViewState view;
    view.lon = 10.1;
    view.lat = 60.05;
    view.height = 5000.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    go::Grid3DItem cloud = small_item();
    cloud.opacity_distance = 10.0; // half within a few metres
    scene.add_object(cloud, "cloud");
    scene.render(device);
    using Picked = std::pair<std::string, long long>;
    // The top layer's cell: (2 x 3 + 1) x 4 + 1
    CHECK(scene.object_at(400.0, 300.0) == Picked{"cloud", 29});

    SUBCASE("through a cell without a value, and one of a clear colour, to none") {
        cloud.levels[29] = NONE;
        scene.add_object(cloud, "cloud");
        CHECK(scene.object_at(400.0, 300.0) == Picked{"cloud", 17});
        cloud.levels[17] = -0.5f;
        cloud.below_colour = "";
        scene.add_object(cloud, "cloud");
        CHECK(scene.object_at(400.0, 300.0).first.empty()); // the cell under it has none
    }
    SUBCASE("a fill in front of it is picked instead; one behind it is not") {
        go::ShapeItem fill;
        fill.closed = true;
        fill.fill_colour = "#80ffffff";
        fill.altitude_mode = "msl";
        const auto at = [&](double alt) {
            fill.rings = {
                {{10.05, 60.0, alt}, {10.15, 60.0, alt}, {10.15, 60.1, alt}, {10.05, 60.1, alt}}};
            scene.add_object(fill, "fill");
            scene.render(device);
            return scene.object_at(400.0, 300.0).first;
        };
        CHECK(at(2000.0) == "fill");
        CHECK(at(20.0) == "cloud");
    }
    SUBCASE("hidden: not picked") {
        scene.set_object_visible("cloud", false);
        CHECK(scene.object_at(400.0, 300.0).first.empty());
    }
}
