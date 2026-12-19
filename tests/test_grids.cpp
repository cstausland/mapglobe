// GlobeGrids: the frames, their
// bounds, a grid's texture (levels, colour table, raster), the colours and the smooth blend
// as the 2D map takes them, the mesh in the air, the surface's draws of a grid on the
// ground, the grid items' parts, and the scene: its texture, its draws, picking a cell, the
// memory given back, and a grid's values given anew.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace gc = mapglobe::globe_chunks;
namespace gd = mapglobe::globe_device;
namespace gg = mapglobe::globe_grids;
namespace gl = mapglobe::globe_lines;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gt = mapglobe::globe_tiles;
using doctest::Approx;

namespace {

constexpr float NONE = std::numeric_limits<float>::quiet_NaN();

gg::GridFrame lonlat(double lon0, double lat0, double dlon, double dlat, int rows, int cols) {
    return gg::GridFrame(gg::LonLatFrame{lon0, lat0, dlon, dlat}, rows, cols);
}

/// 2 x 2 cells across 180: corners at 179, 180.5 and 182 east, 61, 60.5 and 60 north.
gg::GridFrame across_180() {
    gg::CornerFrame f;
    for (int r = 0; r < 3; ++r) {
        for (const double lon : {179.0, -179.5, -178.0}) {
            f.lons.push_back(lon);
            f.lats.push_back(61.0 - 0.5 * r);
        }
    }
    return gg::GridFrame(f, 2, 2);
}

std::vector<gd::Rgba> three_colours() {
    return {{1.0, 0.0, 0.0, 1.0}, {0.0, 1.0, 0.0, 1.0}, {0.0, 0.0, 1.0, 0.5}};
}

std::array<std::uint8_t, 4> texel(const gg::GridTexture& t, int x, int y) {
    const std::size_t at = (static_cast<std::size_t>(y) * t.pixels.width + x) * 4;
    return {t.pixels.rgba[at], t.pixels.rgba[at + 1], t.pixels.rgba[at + 2], t.pixels.rgba[at + 3]};
}

/// The draws of a frame's slices with their uniform rows (float32).
struct Drawn {
    gd::DrawCommand draw;
    std::vector<float> row;
};
std::vector<Drawn> grid_draws(const gd::Frame& frame) {
    std::vector<Drawn> out;
    for (const gd::DepthSlice& slice : frame.passes.back().slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            const auto first = slice.draw_uniforms.begin() +
                               static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
            Drawn d{slice.draws[i], {first, first + gd::DRAW_UNIFORM_FLOATS}};
            if (d.draw.pipeline == gd::PIPELINE_SURFACE &&
                std::lround(d.row[22]) == gd::SURFACE_MODE_GRID) {
                out.push_back(d);
            }
        }
    }
    return out;
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

go::GridItem lonlat_item(int rows, int cols, std::vector<float> levels, double alt = 0.0) {
    go::GridItem item;
    item.frame = gg::LonLatFrame{10.0, 60.875, 0.5, -0.25};
    item.rows = rows;
    item.cols = cols;
    item.levels = std::move(levels);
    item.colours = {"#ff0000", "#00ff00", "#800000ff"};
    item.alt = alt;
    return item;
}

} // namespace

TEST_CASE("grids: frames, as the 2D map's") {
    SUBCASE("lon/lat") {
        const gg::GridFrame f = lonlat(10.0, 61.0, 0.5, -0.25, 4, 6);
        CHECK(f.kind() == "lonlat");
        CHECK_FALSE(f.wrap_cols());
        CHECK(f.seam() == Approx(9.75 - (360.0 - 3.0) / 2.0));
        const auto p = f.cell_position(11.0, 60.5);
        CHECK(p[0] == Approx(2.0));
        CHECK(p[1] == Approx(2.0));
        CHECK(f.cell_position(371.0, 60.5)[0] == Approx(2.0)); // a turn round
        const auto back = f.cell_lonlat(2.0, 2.0);
        CHECK(back[0] == Approx(11.0));
        CHECK(back[1] == Approx(60.5));
        CHECK(f.cell_at(2.4, 1.6) == std::pair{2, 2});
        CHECK(f.cell_at(-0.5, 0.0) == std::pair{0, 0});
        CHECK_FALSE(f.cell_at(-0.51, 0.0));
        CHECK_FALSE(f.cell_at(5.5, 0.0));
        CHECK_FALSE(f.cell_at(std::nan(""), 0.0));
        const auto b = *f.bounds();
        CHECK(b[0] == Approx(9.75));
        CHECK(b[1] == Approx(60.125));
        CHECK(b[2] == Approx(12.75));
        CHECK(b[3] == Approx(61.125));
        // westwards columns
        const gg::GridFrame west = lonlat(12.0, 61.0, -0.5, -0.25, 4, 6);
        CHECK(west.cell_position(10.0, 61.0)[0] == Approx(4.0));
        CHECK((*west.bounds())[0] == Approx(9.25));
    }
    SUBCASE("lon/lat across 180, and all the way round") {
        const gg::GridFrame f = lonlat(179.0, 0.0, 1.0, 1.0, 1, 4);
        CHECK(f.cell_position(-179.0, 0.0)[0] == Approx(2.0));
        const auto b = *f.bounds();
        CHECK(b[0] == Approx(178.5));
        CHECK(b[2] == Approx(182.5));
        const gg::GridFrame round = lonlat(-179.5, 0.0, 1.0, 1.0, 1, 360);
        CHECK(round.wrap_cols());
        CHECK(round.cell_position(179.9, 0.0)[0] == Approx(359.4));
        CHECK(round.cell_at(359.6, 0.0) == std::pair{0, 0});
        CHECK(round.cell_at(-0.6, 0.0) == std::pair{359, 0});
        const auto rb = *round.bounds();
        CHECK(rb[0] == -180.0);
        CHECK(rb[2] == 180.0);
    }
    SUBCASE("local") {
        const gg::GridFrame f(gg::LocalFrame{10.0, 60.0, 30.0, 1.0, 500.0, -1500.0, 1000.0, 1000.0},
                              4, 3);
        // Along the azimuth: x
        const gl::LonLat ahead = gl::wgs84_forward(10.0, 60.0, 30.0, 2500.0);
        const auto p = f.cell_position(ahead.lon, ahead.lat);
        CHECK(p[0] == Approx(2.0).epsilon(1e-9));
        CHECK(p[1] == Approx(1.5).epsilon(1e-9));
        // To its right: +y
        const gl::LonLat right = gl::wgs84_forward(10.0, 60.0, 120.0, 1000.0);
        CHECK(f.cell_position(right.lon, right.lat)[1] == Approx(2.5).epsilon(1e-9));
        const auto there = f.cell_lonlat(1.3, 2.7);
        const auto again = f.cell_position(there[0], there[1]);
        CHECK(again[0] == Approx(1.3).epsilon(1e-9));
        CHECK(again[1] == Approx(2.7).epsilon(1e-9));
        const gg::GridFrame left(
            gg::LocalFrame{10.0, 60.0, 30.0, -2.0, 500.0, -1500.0, 1000.0, 1000.0}, 4, 3);
        CHECK(left.cell_position(right.lon, right.lat)[1] == Approx(0.5).epsilon(1e-9));
    }
    SUBCASE("polar: all round, and a sector anticlockwise") {
        const gg::GridFrame f(gg::PolarFrame{15.0, 68.0, 500.0, 1000.0, 0.5, 1.0}, 360, 100);
        CHECK(f.wrap_rows());
        CHECK(f.azimuth_start() == Approx(0.5));
        const gl::LonLat p = gl::wgs84_forward(15.0, 68.0, 45.2, 20300.0);
        const auto c = f.cell_position(p.lon, p.lat);
        CHECK(c[0] == Approx(19.8).epsilon(1e-9));
        CHECK(c[1] == Approx(44.7).epsilon(1e-9));
        const gl::LonLat north = gl::wgs84_forward(15.0, 68.0, 359.95, 4800.0);
        CHECK(f.cell_at(f.cell_position(north.lon, north.lat)[0],
                        f.cell_position(north.lon, north.lat)[1]) == std::pair{4, 359});
        const auto at = f.cell_lonlat(19.8, 44.7);
        CHECK(at[0] == Approx(p.lon));
        CHECK(at[1] == Approx(p.lat));
        const gg::GridFrame sector(gg::PolarFrame{15.0, 68.0, 500.0, 1000.0, 0.0, -1.0}, 90, 10);
        CHECK_FALSE(sector.wrap_rows());
        CHECK(sector.azimuth_start() == Approx(135.5));
        const gl::LonLat west = gl::wgs84_forward(15.0, 68.0, 350.0, 3000.0);
        CHECK(sector.cell_position(west.lon, west.lat)[1] == Approx(10.0).epsilon(1e-9));
        const gl::LonLat east = gl::wgs84_forward(15.0, 68.0, 100.0, 3000.0);
        CHECK(sector.cell_position(east.lon, east.lat)[1] == Approx(-100.0).epsilon(1e-9));
        // Round a pole
        const gg::GridFrame pole(gg::PolarFrame{0.0, 89.5, 500.0, 1000.0, 0.5, 1.0}, 360, 200);
        const auto b = *pole.bounds();
        CHECK(b[0] == -180.0);
        CHECK(b[2] == 180.0);
        CHECK(b[3] == 90.0);
        CHECK(b[1] < 88.0);
    }
    SUBCASE("corners") {
        const gg::GridFrame f = across_180();
        CHECK(f.corners());
        CHECK(std::isnan(f.cell_position(179.5, 60.5)[0]));
        const auto centre = f.cell_lonlat(0.0, 0.0);
        CHECK(centre[0] == Approx(179.75));
        CHECK(centre[1] == Approx(60.75));
        const auto b = *f.bounds();
        CHECK(b[0] == Approx(179.0));
        CHECK(b[2] == Approx(182.0));
        CHECK(b[1] == Approx(60.0));
        CHECK(b[3] == Approx(61.0));
        gg::CornerFrame holed = std::get<gg::CornerFrame>(f.frame());
        holed.lons[4] = std::nan(""); // the middle corner
        const gg::GridFrame h(holed, 2, 2);
        CHECK_FALSE(h.has_corners(0, 0));
        CHECK_FALSE(h.has_corners(1, 1));
        CHECK_FALSE(h.bounds());
    }
    SUBCASE("refused") {
        CHECK_THROWS_AS(lonlat(0.0, 0.0, 0.0, 1.0, 1, 1), std::invalid_argument);
        CHECK_THROWS_AS(lonlat(0.0, 0.0, 1.0, 1.0, 0, 1), std::invalid_argument);
        CHECK_THROWS_AS(gg::GridFrame(gg::PolarFrame{0.0, 95.0, 0.0, 1.0, 0.0, 1.0}, 1, 1),
                        std::invalid_argument);
        CHECK_THROWS_AS(gg::GridFrame(gg::CornerFrame{{0.0, 1.0}, {0.0, 1.0}}, 1, 1),
                        std::invalid_argument);
    }
}

TEST_CASE("grids: the longitudes intervals cover") {
    auto c = gg::lon_cover({{10.0, 12.0}, {11.0, 14.0}});
    CHECK(c[0] == 10.0);
    CHECK(c[1] == 14.0);
    c = gg::lon_cover({{179.0, 181.0}, {-170.0, -160.0}});
    CHECK(c[0] == 179.0);
    CHECK(c[1] == 200.0);
    c = gg::lon_cover({{-180.0, 0.0}, {0.0, 179.0}, {179.0, 181.0}});
    CHECK(c[0] == -180.0); // no gap left
    CHECK(c[1] == 180.0);
    c = gg::lon_cover({{0.0, 100.0}, {130.0, 220.0}, {240.0, 340.0}});
    CHECK(c[0] == Approx(130.0)); // the widest gap, 100 to 130, left out
    CHECK(c[1] - c[0] == Approx(330.0));
}

TEST_CASE("grids: the texture, the colours and the smooth blend") {
    const gg::GridFrame f = lonlat(10.0, 61.0, 0.5, -0.25, 2, 2);
    const std::vector<float> levels = {0.0f, 1.0f, 0.5f, NONE};
    const gd::Rgba below = {0.0, 0.0, 0.0, 0.5};
    const gg::GridTexture t = gg::grid_texture(f, levels, three_colours(), below, true);
    CHECK(t.pixels.width == gg::TEXTURE_WIDTH);
    CHECK(t.pixels.height == 2);
    CHECK(t.table_row == 1);
    CHECK(t.colours == 3);
    CHECK(t.raster_kind == gg::RASTER_NONE); // a lon/lat frame needs none
    CHECK(t.level(1) == 1.0f);
    CHECK(t.level(2) == 0.5f);
    CHECK_FALSE(t.level(3));
    CHECK(texel(t, 3, 0) == std::array<std::uint8_t, 4>{255, 255, 255, 255});
    CHECK(texel(t, 2, 0) == std::array<std::uint8_t, 4>{0, 0, 0, 63}); // 0.5f, little endian
    CHECK(texel(t, 0, 1) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    CHECK(texel(t, 2, 1) == std::array<std::uint8_t, 4>{0, 0, 255, 128});
    CHECK(texel(t, 3, 1) == std::array<std::uint8_t, 4>{0, 0, 0, 128}); // below
    CHECK_THROWS_AS(gg::grid_texture(f, std::vector<float>(3, 0.0f), three_colours(), below, true),
                    std::invalid_argument);
    CHECK_THROWS_AS(gg::grid_texture(f, levels, {}, below, true), std::invalid_argument);

    SUBCASE("colours: floor(level x n), the last above 1, below below 0") {
        CHECK(gg::colour_index(0.0f, 4) == 0);
        CHECK(gg::colour_index(0.25f, 4) == 1);
        CHECK(gg::colour_index(0.999f, 4) == 3);
        CHECK(gg::colour_index(1.0f, 4) == 3);
        CHECK(gg::colour_index(5.0f, 4) == 3);
        CHECK(gg::colour_index(-0.1f, 4) == 4);
        CHECK_FALSE(gg::colour_index(NONE, 4));
    }
    SUBCASE("smooth: the four nearest that have a level") {
        CHECK(*gg::blended_level(f, t, 0.0, 0.0) == Approx(0.0));
        CHECK(*gg::blended_level(f, t, 0.5, 0.0) == Approx(0.5));
        CHECK(*gg::blended_level(f, t, 0.5, 0.5) == Approx(0.5)); // (0 + 1 + 0.5) / 3
        CHECK(*gg::blended_level(f, t, 0.25, 0.5) ==
              Approx((0.375 * 0.0 + 0.125 * 1.0 + 0.375 * 0.5) / 0.875));
        CHECK(*gg::blended_level(f, t, -0.3, 0.0) == Approx(0.0)); // outside: left out
        CHECK_FALSE(gg::blended_level(f, t, 1.0, 1.0));            // only its own, which has none
        // Across the seam of a grid all the way round
        const gg::GridFrame round = lonlat(-179.5, 0.0, 1.0, 1.0, 1, 360);
        std::vector<float> ramp;
        for (int c = 0; c < 360; ++c) {
            ramp.push_back(static_cast<float>(c) / 360.0f);
        }
        const gg::GridTexture rt = gg::grid_texture(round, ramp, three_colours(), below, false);
        CHECK(*gg::blended_level(round, rt, -0.25, 0.0) ==
              Approx(0.25 * 359.0 / 360.0).epsilon(1e-6));
    }
    SUBCASE("a local frame's raster: its cell positions") {
        const gg::GridFrame local(
            gg::LocalFrame{10.0, 60.0, 30.0, 1.0, 500.0, -1500.0, 1000.0, 1000.0}, 4, 3);
        const std::vector<float> twelve(12, 0.5f);
        const gg::GridTexture lt = gg::grid_texture(local, twelve, three_colours(), below, true);
        CHECK(lt.raster_kind == gg::RASTER_CELLS);
        CHECK(lt.raster_row == 2);
        CHECK(lt.raster_width == gg::RASTER_POINTS);
        CHECK(lt.pixels.height == 2 + (2 * 129 * 129 + 2047) / 2048);
        const auto there = local.cell_lonlat(1.3, 2.7);
        const auto r = *lt.raster_at(there[0], there[1]);
        CHECK(r[0] == Approx(1.3).epsilon(1e-4));
        CHECK(r[1] == Approx(2.7).epsilon(1e-4));
        CHECK_FALSE(lt.raster_at(there[0] + 1.0, there[1]));
        CHECK(gg::grid_texture(local, twelve, three_colours(), below, false).raster_kind ==
              gg::RASTER_NONE);
    }
    SUBCASE("a polar frame's raster: east and north metres") {
        const gg::GridFrame polar(gg::PolarFrame{15.0, 68.0, 500.0, 1000.0, 0.5, 1.0}, 360, 100);
        const gg::GridTexture pt =
            gg::grid_texture(polar, std::vector<float>(36000, 0.5f), three_colours(), below, true);
        CHECK(pt.raster_kind == gg::RASTER_POLAR);
        const gl::LonLat p = gl::wgs84_forward(15.0, 68.0, 45.2, 20300.0);
        const auto r = *pt.raster_at(p.lon, p.lat);
        const double a = 45.2 * 3.14159265358979323846 / 180.0;
        CHECK(std::abs(r[0] - 20300.0 * std::sin(a)) < 2.0);
        CHECK(std::abs(r[1] - 20300.0 * std::cos(a)) < 2.0);
    }
    SUBCASE("a corner frame's raster: the cells, to their edges") {
        const gg::GridFrame corners = across_180();
        const gg::GridTexture ct =
            gg::grid_texture(corners, std::vector<float>(4, 0.5f), three_colours(), below, true);
        CHECK(ct.raster_kind == gg::RASTER_CELLS);
        const auto cell_of = [&](double lon, double lat) -> std::optional<std::pair<int, int>> {
            const auto r = ct.raster_at(lon, lat);
            return r ? corners.cell_at((*r)[0], (*r)[1]) : std::nullopt;
        };
        CHECK(cell_of(179.75, 60.75) == std::pair{0, 0});
        CHECK(cell_of(-178.75, 60.75) == std::pair{1, 0});
        CHECK(cell_of(179.75, 60.25) == std::pair{0, 1});
        CHECK(cell_of(-178.2, 60.1) == std::pair{1, 1});
        CHECK(cell_of(179.01, 60.6) == std::pair{0, 0});
        CHECK(cell_of(179.6, 60.52) == std::pair{0, 0});
        CHECK(cell_of(179.6, 60.48) == std::pair{0, 1});
        CHECK_FALSE(cell_of(178.0, 60.5));
        // A cell without its corners has no level
        gg::CornerFrame holed = std::get<gg::CornerFrame>(corners.frame());
        holed.lons[2] = std::nan(""); // the top right corner
        const gg::GridFrame h(holed, 2, 2);
        const gg::GridTexture ht =
            gg::grid_texture(h, std::vector<float>(4, 0.5f), three_colours(), below, true);
        CHECK_FALSE(ht.level(1));
        CHECK(ht.level(0) == 0.5f);
    }
}

TEST_CASE("grids: the mesh in the air") {
    const gg::GridMesh small = gg::grid_mesh(lonlat(10.0, 61.0, 0.5, -0.25, 2, 2));
    CHECK(small.width == gg::MESH_MIN_STEPS + 1);
    CHECK(small.height == gg::MESH_MIN_STEPS + 1);
    CHECK(small.quads.empty());
    CHECK(small.fx.front() == -0.5);
    CHECK(small.fx.back() == 1.5);
    CHECK(small.lons.front() == Approx(9.75));
    CHECK(small.lats.back() == Approx(60.625));
    const gg::GridMesh wide = gg::grid_mesh(lonlat(-179.5, 0.0, 1.0, 1.0, 1, 360));
    CHECK(wide.width == gg::MESH_MAX_STEPS + 1);
    const gg::GridMesh polar =
        gg::grid_mesh(gg::GridFrame(gg::PolarFrame{15.0, 68.0, 500.0, 1000.0, 0.5, 1.0}, 360, 100));
    CHECK(polar.width == gg::MESH_MIN_STEPS + 1);
    CHECK(polar.height == 121); // 3 degrees a step round
    const gg::GridMesh corners = gg::grid_mesh(across_180());
    CHECK(corners.width == 3);
    CHECK(corners.height == 3);
    CHECK(corners.quads == std::vector<std::uint8_t>{1, 1, 1, 1});
    CHECK(corners.lons[1] == Approx(-179.5));
    CHECK(corners.fx[1] == 0.5);
    CHECK(corners.fy[3] == 0.5);
}

TEST_CASE("grids: the surface's draws of a grid on the ground") {
    const auto tile_at = [](double lon, double lat) {
        const double size = 180.0 / 128.0;
        return gt::SurfaceTile(7, static_cast<int>((lon + 180.0) / size),
                               static_cast<int>((90.0 - lat) / size), nullptr);
    };
    const auto part_of = [&](const gg::GridFrame& frame, int cells) {
        const gg::GridMesh mesh = gg::grid_mesh(frame);
        return gg::GridPart(gc::SetId{"g", "grid", true}, frame, std::vector<float>(cells, 0.5f),
                            three_colours(), {0.0, 0.0, 0.0, 0.0}, true, 0.75, mesh,
                            std::vector<double>(mesh.lons.size(), 0.0), true);
    };
    SUBCASE("lon/lat: s, t the cell position, once a tile") {
        const gg::GridPart part = part_of(lonlat(10.0, 61.0, 0.5, -0.25, 4, 6), 24);
        const gt::GroundImage g = part.ground_image(9);
        CHECK(g.mode == gd::SURFACE_MODE_GRID);
        CHECK(g.seam);
        CHECK(g.constants[4] == 1.0); // smooth
        CHECK(g.constants[13] == Approx(720.0));
        gt::SurfaceTiles surface;
        surface.ground_images = {g};
        const gt::SurfaceTile tile = tile_at(11.0, 60.5);
        const std::vector<gt::DrawSpec> specs = surface.image_specs(tile);
        REQUIRE(specs.size() == 1);
        const gt::DrawSpec& s = specs[0];
        CHECK(s.texture == 9);
        CHECK(s.opacity == 0.75);
        CHECK(s.s_offset == Approx((tile.west - 10.0) / 0.5));
        CHECK(s.s_scale == Approx((tile.east - tile.west) / 0.5));
        CHECK(s.t_offset == Approx((tile.north - 61.0) / -0.25));
        CHECK(s.t_scale == Approx((tile.north - tile.south) / 0.25));
        CHECK(s.clip[0] == 6.0);
        CHECK(s.fill[3] == 3.0);
        CHECK(surface.image_specs(tile_at(40.0, 60.5)).empty());
        // Across 180: the turn with the tile's middle in the grid's
        const gg::GridPart over = part_of(lonlat(179.0, 0.0, 1.0, 1.0, 1, 4), 4);
        surface.ground_images = {over.ground_image(3)};
        const gt::SurfaceTile east = tile_at(-179.0, 0.5);
        const std::vector<gt::DrawSpec> turned = surface.image_specs(east);
        REQUIRE(turned.size() == 1);
        CHECK(turned[0].s_offset == Approx(east.west + 360.0 - 179.0));
    }
    SUBCASE("local: s, t the raster position, once for each turn") {
        const gg::GridFrame local(
            gg::LocalFrame{10.0, 60.0, 30.0, 1.0, 500.0, -1500.0, 1000.0, 1000.0}, 4, 3);
        const gg::GridPart part = part_of(local, 12);
        const gt::GroundImage g = part.ground_image(5);
        CHECK_FALSE(g.seam);
        CHECK(g.constants[5] == gg::RASTER_CELLS);
        const auto& b = part.made.raster_bounds;
        const double x = g.to_image[0] * b[2] + g.to_image[2];
        const double y = g.to_image[4] * b[1] + g.to_image[5];
        CHECK(x == Approx(gg::RASTER_POINTS - 1));
        CHECK(y == Approx(gg::RASTER_POINTS - 1));
        gt::SurfaceTiles surface;
        surface.ground_images = {g};
        CHECK(surface.image_specs(tile_at(10.0, 60.0)).size() == 1);
    }
}

TEST_CASE("grids: items and their parts") {
    SUBCASE("refused") {
        go::GridItem short_of = lonlat_item(2, 2, {0.5f, 0.5f, 0.5f});
        CHECK_THROWS_AS(go::validate(short_of), std::invalid_argument);
        go::GridItem no_colours = lonlat_item(1, 1, {0.5f});
        no_colours.colours.clear();
        CHECK_THROWS_AS(go::validate(no_colours), std::invalid_argument);
        go::GridItem bad = lonlat_item(1, 1, {0.5f});
        bad.colours = {"red"};
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        go::GridItem bad_below = lonlat_item(1, 1, {0.5f});
        bad_below.below_colour = "#12";
        CHECK_THROWS_AS(go::validate(bad_below), std::invalid_argument);
        go::GridItem bright = lonlat_item(1, 1, {0.5f});
        bright.opacity = 2.0;
        CHECK_THROWS_AS(go::validate(bright), std::invalid_argument);
        go::GridItem flat = lonlat_item(1, 1, {0.5f});
        flat.frame = gg::LonLatFrame{0.0, 0.0, 0.0, 1.0};
        CHECK_THROWS_AS(go::validate(flat), std::invalid_argument);
        CHECK_NOTHROW(go::validate(lonlat_item(1, 1, {0.5f})));
    }
    SUBCASE("on the ground") {
        const go::Item item = lonlat_item(4, 2, std::vector<float>(8, 0.5f));
        CHECK(go::altitude_mode_of(item) == "ground");
        CHECK(go::map_outline(item).empty());
        const std::vector<go::Part> parts = go::build_parts(item, "cells");
        REQUIRE(parts.size() == 1);
        CHECK(parts[0].kind == go::PartKind::grids);
        const auto& part = static_cast<const gg::GridPart&>(*parts[0].set);
        CHECK(part.set_id.second == "grid");
        CHECK(part.ground);
        CHECK(part.path.empty());
        CHECK(part.vertices.empty()); // the surface draws it
        CHECK(part.high == 0.0);
        CHECK(part.own_pixels() != nullptr);
        CHECK(part.hit_ground(10.5, 60.3) == 5);
        CHECK_FALSE(part.hit_ground(11.0, 60.3));
    }
    SUBCASE("in the air") {
        go::GridItem air =
            lonlat_item(4, 2, {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, NONE, 0.7f, 0.8f}, 3000.0);
        air.opacity = 0.5;
        CHECK(go::altitude_mode_of(air) == "msl");
        const std::vector<go::Part> parts = go::build_parts(air, "cells");
        REQUIRE(parts.size() == 1);
        const auto& part = static_cast<const gg::GridPart&>(*parts[0].set);
        CHECK_FALSE(part.ground);
        CHECK(part.low == 3000.0);
        CHECK(part.high == 3000.0);
        CHECK(part.vertices.size() == 33 * 33 * gd::SURFACE_VERTEX_FLOATS);
        CHECK(part.indices.size() == 32 * 32 * 6);
        CHECK(part.made.raster_kind == gg::RASTER_NONE);
        CHECK(part.hit_air(1.2, 0.9) == 3);
        CHECK_FALSE(part.hit_air(1.0, 2.0)); // no level
        gd::Row row{};
        part.air_row(row);
        CHECK(row[22] == gd::SURFACE_MODE_GRID);
        CHECK(row[23] == 0.5);
        CHECK(row[28] == 2.0);
        CHECK(row[29] == 4.0);
        CHECK(row[41] == 0.0); // no turn round in the air
        CHECK(std::get<go::GridItem>(go::scaled(air, 2.0)).alt == 6000.0);
    }
    SUBCASE("corners without a cell that has its four: no part") {
        go::GridItem none;
        none.frame = gg::CornerFrame{std::vector<double>(4, std::nan("")),
                                     std::vector<double>(4, std::nan(""))};
        none.rows = 1;
        none.cols = 1;
        none.levels = {0.5f};
        none.colours = {"#ff0000"};
        CHECK(go::build_parts(none, "none").empty());
    }
}

TEST_CASE("grids: the scene makes the texture, draws it and picks cells") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.5;
    view.lat = 60.3;
    view.height = 300000.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    go::GridItem ground = lonlat_item(4, 2, {0.1f, 0.2f, NONE, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f});
    ground.opacity = 0.8;
    scene.add_object(ground, "ground");
    // A radar 5.56 km south of the middle, 5 km up: the middle in ray 0, gate 5
    go::GridItem air;
    air.frame = gg::PolarFrame{10.5, 60.25, 500.0, 1000.0, 0.0, 1.0};
    air.rows = 360;
    air.cols = 10;
    air.levels.assign(3600, 0.5f);
    air.colours = {"#ffff00"};
    air.alt = 5000.0;
    air.opacity = 0.6;
    air.smooth = true;
    scene.add_object(air, "air");

    const gd::Frame frame = scene.render(device);
    int made = 0;
    for (const auto& s : scene.images.sets) {
        const auto& part = static_cast<const gg::GridPart&>(*s);
        REQUIRE(part.texture != 0);
        CHECK(device.textures.at(part.texture) ==
              std::pair{gg::TEXTURE_WIDTH, part.made.pixels.height});
        ++made;
    }
    CHECK(made == 2);
    int on_tiles = 0;
    int in_the_air = 0;
    for (const Drawn& d : grid_draws(frame)) {
        if (d.row[23] == 0.6f) {
            ++in_the_air;
            CHECK(d.row[28] == 10.0f);
            CHECK(d.row[31] == 1.0f); // rays all round
            CHECK(d.row[32] == 1.0f); // smooth
            CHECK(d.row[33] == 0.0f); // no raster in the air
        } else {
            ++on_tiles;
            CHECK(d.row[23] == 0.8f);
            CHECK(d.row[41] == 720.0f); // a turn of cell positions
        }
    }
    CHECK(on_tiles >= 1);
    CHECK(in_the_air >= 1);

    SUBCASE("picked: a cell in the air, through one without a level, on the ground") {
        CHECK(scene.object_at(400.0, 300.0) == std::pair<std::string, long long>{"air", 5});
        air.levels[5] = NONE;
        scene.add_object(air, "air");
        scene.render(device);
        CHECK(scene.object_at(400.0, 300.0) == std::pair<std::string, long long>{"ground", 5});
        const double lon[1] = {10.0};
        const double lat[1] = {60.625}; // cell 2, without a level
        const auto empty = scene.screen_points(lon, lat);
        REQUIRE(empty.seen.at(0));
        scene.remove_object_id("air");
        scene.render(device);
        CHECK(scene.object_at(empty.x[0], empty.y[0]).first.empty());
        const double lon1[1] = {10.5};
        const double lat1[1] = {60.875};
        const auto first = scene.screen_points(lon1, lat1);
        CHECK(scene.object_at(first.x[0], first.y[0]) ==
              std::pair<std::string, long long>{"ground", 1});
    }
    SUBCASE("made again after the GPU was lost, given back when removed") {
        std::vector<int> before;
        for (const auto& s : scene.images.sets) {
            before.push_back(static_cast<const gg::GridPart&>(*s).texture);
        }
        scene.gpu_lost();
        for (const auto& s : scene.images.sets) {
            CHECK(static_cast<const gg::GridPart&>(*s).texture == 0);
        }
        scene.render(device);
        std::vector<int> again;
        for (const auto& s : scene.images.sets) {
            const int texture = static_cast<const gg::GridPart&>(*s).texture;
            CHECK(device.textures.contains(texture));
            CHECK(std::find(before.begin(), before.end(), texture) == before.end());
            again.push_back(texture);
        }
        scene.remove_object_id("ground");
        scene.remove_object_id("air");
        scene.render(device);
        for (const int texture : again) {
            CHECK_FALSE(device.textures.contains(texture));
        }
        CHECK(grid_draws(scene.render(device)).empty());
    }
    SUBCASE("larger than the device allows: not drawn") {
        device.caps.max_texture_size = 4;
        go::GridItem other = ground;
        other.frame = gg::LonLatFrame{11.0, 60.875, 0.5, -0.25};
        scene.add_object(other, "other");
        scene.render(device);
        const auto* part = scene.images.find(gc::SetId{"other", "grid", true});
        REQUIRE(part != nullptr);
        CHECK(static_cast<const gg::GridPart*>(part)->texture == 0);
    }
}

TEST_CASE("grids: values given anew") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.5;
    view.lat = 60.3;
    view.height = 300000.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    go::GridItem ground = lonlat_item(4, 2, {0.1f, 0.2f, NONE, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f});
    scene.add_object(ground, "ground");
    // A radar 5.56 km south of the middle, 5 km up: the middle in ray 0, gate 5
    go::GridItem air;
    air.frame = gg::PolarFrame{10.5, 60.25, 500.0, 1000.0, 0.0, 1.0};
    air.rows = 360;
    air.cols = 10;
    air.levels.assign(3600, 0.5f);
    air.colours = {"#ffff00"};
    air.alt = 5000.0;
    scene.add_object(air, "air");
    scene.render(device);
    const auto part_of = [&](const std::string& id) {
        const auto* set = scene.images.find(gc::SetId{id, "grid", true});
        REQUIRE(set != nullptr);
        return static_cast<const gg::GridPart*>(set);
    };
    const gg::GridPart* air_part = part_of("air");
    const gg::GridPart* ground_part = part_of("ground");
    const int air_texture = air_part->texture;
    const int ground_texture = ground_part->texture;
    const int air_vertices = air_part->vertex_buffer;
    REQUIRE(air_texture != 0);
    REQUIRE(ground_texture != 0);
    REQUIRE(air_vertices != 0);
    CHECK(scene.object_at(400.0, 300.0) == std::pair<std::string, long long>{"air", 5});
    const std::size_t textures = device.textures.size();

    SUBCASE("in the air: the same part and texture, its levels replaced") {
        std::vector<float> levels(3600, 0.25f);
        levels[5] = NONE;
        scene.set_grid_values("air", levels);
        CHECK(part_of("air") == air_part); // not built again
        CHECK(air_part->changed_rows == 2);
        const std::size_t updates = device.updates.size();
        scene.render(device);
        REQUIRE(device.updates.size() == updates + 1);
        // 3600 levels: the first two rows of 2048 texels; the colour table is left
        CHECK(device.updates.back() == std::tuple{air_texture, 0, 0, gg::TEXTURE_WIDTH, 2});
        CHECK(air_part->texture == air_texture);
        CHECK(air_part->vertex_buffer == air_vertices);
        CHECK(air_part->changed_rows == 0);
        CHECK(device.textures.size() == textures);
        CHECK_FALSE(air_part->made.level(5));
        CHECK(*air_part->made.level(6) == 0.25f);
        CHECK(air_part->levels[6] == 0.25f);
        // Through the cell without a level now
        CHECK(scene.object_at(400.0, 300.0) == std::pair<std::string, long long>{"ground", 5});
        scene.render(device);
        CHECK(device.updates.size() == updates + 1); // given once
        // Its item took them: made again (here by a new exaggeration), it keeps them
        const auto& item = std::get<go::GridItem>(scene.objects.at("air").item);
        CHECK(std::isnan(item.levels[5]));
        CHECK(item.levels[6] == 0.25f);
        scene.set_vertical_exaggeration(2.0);
        scene.render(device);
        CHECK_FALSE(part_of("air")->made.level(5));
        CHECK(*part_of("air")->made.level(6) == 0.25f);
    }
    SUBCASE("on the ground: the tiles draw the same texture with the new levels") {
        scene.set_grid_values("ground",
                              std::vector<float>{0.1f, NONE, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 2.0f});
        const gd::Frame frame = scene.render(device);
        CHECK(device.updates.back() == std::tuple{ground_texture, 0, 0, gg::TEXTURE_WIDTH, 1});
        CHECK(ground_part->texture == ground_texture);
        CHECK(*ground_part->made.level(2) == 0.3f);
        CHECK_FALSE(ground_part->made.level(1));
        CHECK(*ground_part->made.level(7) == 2.0f);
        int drawn = 0;
        for (const Drawn& d : grid_draws(frame)) {
            drawn += d.draw.texture == ground_texture ? 1 : 0;
        }
        CHECK(drawn >= 1);
        const double lon[2] = {10.5, 10.0};
        const double lat[2] = {60.875, 60.625}; // cells 1 (none now) and 2 (a level now)
        const auto at = scene.screen_points(lon, lat);
        REQUIRE(at.seen.at(0));
        REQUIRE(at.seen.at(1));
        CHECK(scene.object_at(at.x[0], at.y[0]).first.empty());
        CHECK(scene.object_at(at.x[1], at.y[1]) == std::pair<std::string, long long>{"ground", 2});
    }
    SUBCASE("after the GPU was lost: made with the new levels") {
        scene.set_grid_values("ground", std::vector<float>(8, 0.9f));
        scene.gpu_lost();
        const std::size_t updates = device.updates.size();
        scene.render(device);
        CHECK(device.updates.size() == updates); // made whole, not updated
        CHECK(ground_part->texture != 0);
        CHECK(ground_part->changed_rows == 0);
        CHECK(*ground_part->made.level(2) == 0.9f);
    }
    SUBCASE("refused: nothing changes") {
        go::SphereItem sphere;
        sphere.lon = 10.5;
        sphere.lat = 60.3;
        scene.add_object(sphere, "sphere");
        const std::vector<float> eight(8, 0.3f);
        CHECK(error_of([&] { scene.set_grid_values("x", eight); }) == "there is no object x");
        CHECK(error_of([&] { scene.set_grid_values("sphere", eight); }) ==
              "only a grid takes values");
        CHECK(error_of([&] { scene.set_grid_values("ground", std::span(eight).first(7)); }) ==
              "a grid needs rows x cols levels");
        CHECK(ground_part->changed_rows == 0);
        CHECK(*ground_part->made.level(0) == 0.1f);
        CHECK(std::get<go::GridItem>(scene.objects.at("ground").item).levels[0] == 0.1f);
    }
    SUBCASE("larger than the device allows: kept, not given to it") {
        device.caps.max_texture_size = 4;
        go::GridItem other = ground;
        other.frame = gg::LonLatFrame{11.0, 60.875, 0.5, -0.25};
        scene.add_object(other, "other");
        scene.render(device);
        const std::size_t updates = device.updates.size();
        scene.set_grid_values("other", std::vector<float>(8, 0.6f));
        scene.render(device);
        CHECK(device.updates.size() == updates);
        CHECK(part_of("other")->texture == 0);
        CHECK(*part_of("other")->made.level(3) == 0.6f);
    }
}

TEST_CASE("grids: values given anew to a million cells, timed") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.0;
    view.lat = 60.0;
    view.height = 2000000.0;
    scene.apply_view_state(view);
    constexpr int ROWS = 500;
    constexpr int COLS = 2000;
    go::GridItem grid;
    grid.frame = gg::LonLatFrame{0.0, 65.0, 0.01, -0.02};
    grid.rows = ROWS;
    grid.cols = COLS;
    grid.levels.assign(static_cast<std::size_t>(ROWS) * COLS, 0.5f);
    grid.colours = {"#ff0000", "#00ff00", "#0000ff"};
    auto start = std::chrono::steady_clock::now();
    scene.add_object(grid, "coverage");
    scene.render(device);
    const double added = seconds_since(start);
    std::vector<float> levels(grid.levels.size());
    double given = 0.0;
    for (int tick = 0; tick < 5; ++tick) {
        for (std::size_t k = 0; k < levels.size(); ++k) {
            levels[k] = static_cast<float>((k + static_cast<std::size_t>(tick) * 7) % 100) / 100.0f;
        }
        start = std::chrono::steady_clock::now();
        scene.set_grid_values("coverage", levels);
        scene.render(device);
        given += seconds_since(start) / 5.0;
    }
    const auto* part =
        static_cast<const gg::GridPart*>(scene.images.find(gc::SetId{"coverage", "grid", true}));
    REQUIRE(part != nullptr);
    CHECK(*part->made.level(123457) == levels[123457]);
    CHECK(device.updates.back() ==
          std::tuple{part->texture, 0, 0, gg::TEXTURE_WIDTH, (ROWS * COLS + 2047) / 2048});
    MESSAGE("a grid of a million cells: added and drawn in "
            << added * 1000.0 << " ms, its values given anew " << given * 1000.0 << " ms");
    CHECK(given < added);
}
