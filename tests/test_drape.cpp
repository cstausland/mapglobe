// GlobeDrape and the floor: a
// terrain mesh's grid as the surface drawn; lines and fills draped on it, cut at its
// triangles; the parts of objects that reach down to the floor. The scene's part
// (points on the surface drawn, the drapes it draws, and the frame without terrain) is in
// test_heights.cpp.

#include <mapglobe/core/globe_drape.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace {

namespace gc = mapglobe::globe_chunks;
namespace gd = mapglobe::globe_device;
namespace gdr = mapglobe::globe_drape;
namespace gl = mapglobe::globe_lines;
namespace gm = mapglobe::globe_math;
namespace gmesh = mapglobe::globe_meshes;
namespace go = mapglobe::globe_objects;
namespace gt = mapglobe::globe_tiles;
using mapglobe::Vec3;

constexpr double DEG = std::numbers::pi / 180.0;

struct Area {
    double west;
    double east;
    double south;
    double north;
};

/// The surface's tile (z, x, y): two tiles of 180 degrees at z 0.
Area surface_tile(int z, int x, int y) {
    const double size = 180.0 / (1 << z);
    return {-180.0 + x * size, -180.0 + (x + 1) * size, 90.0 - (y + 1) * size, 90.0 - y * size};
}

/// Hills, the same at -180 and 180 degrees.
double hills(double lon, double lat) {
    return 1000.0 + 800.0 * std::sin(lon * 7.0 * DEG) * std::cos(lat * 5.0 * DEG);
}

gt::TerrainGrid grid_of(const Area& t) {
    const auto [lons, lats] = gt::mesh_ring(t.west, t.east, t.south, t.north, gt::GRID);
    std::vector<double> heights;
    for (const double lat : lats) {
        for (const double lon : lons) {
            heights.push_back(hills(lon, lat));
        }
    }
    const gt::TileMesh mesh =
        gt::build_terrain_mesh(t.west, t.east, t.south, t.north, gt::GRID, heights, 50.0);
    return gt::TerrainGrid::of_mesh(mesh, t.west, t.east, t.south, t.north, gt::GRID);
}

/// The grid coordinates of a point (its longitude brought to the tile's side of 180).
std::array<double, 2> grid_xy(const gt::TerrainGrid& g, Vec3 p) {
    const gm::Geodetic geo = gm::point_to_geodetic(p);
    const double middle = 0.5 * (g.west + g.east);
    const double lon = geo.lon + 360.0 * std::round((middle - geo.lon) / 360.0);
    return {g.grid_x(lon), g.grid_y(geo.lat)};
}

/// The corners of the grid's triangle in cell (c, r), its north-west half or the other, as
/// build_indices has them.
std::array<Vec3, 3> triangle(const gt::TerrainGrid& g, int c, int r, bool north_west) {
    const auto i0 = static_cast<std::size_t>(r * g.n + c);
    const std::size_t i1 = i0 + 1;
    const std::size_t i2 = i0 + static_cast<std::size_t>(g.n);
    const std::size_t i3 = i2 + 1;
    if (north_west) {
        return {g.vertex(i0), g.vertex(i2), g.vertex(i1)};
    }
    return {g.vertex(i1), g.vertex(i2), g.vertex(i3)};
}

/// How far a point is from the plane of the grid's triangle under it (metres).
double off_surface(const gt::TerrainGrid& g, Vec3 p) {
    const auto [x, y] = grid_xy(g, p);
    const int c = std::clamp(static_cast<int>(std::floor(x)), 0, g.n - 2);
    const int r = std::clamp(static_cast<int>(std::floor(y)), 0, g.n - 2);
    const auto [a, b, d] = triangle(g, c, r, (x - c) + (y - r) <= 1.0);
    return std::abs(dot(p - a, gm::normalize(cross(b - a, d - a))));
}

/// The grid coordinates of points that lie in one of the grid's triangles, found from
/// that triangle (exactly: a point between the vertices is a few thousandths of a cell from
/// where its own longitude and latitude would put it); nullopt if no triangle near them
/// holds them all.
template <std::size_t N>
std::optional<std::array<std::array<double, 2>, N>>
in_one_triangle(const gt::TerrainGrid& g, const std::array<Vec3, N>& points) {
    Vec3 middle{0.0, 0.0, 0.0};
    for (const Vec3& p : points) {
        middle = middle + p * (1.0 / N);
    }
    const auto [gx, gy] = grid_xy(g, middle);
    const int c0 = std::clamp(static_cast<int>(std::floor(gx)), 0, g.n - 2);
    const int r0 = std::clamp(static_cast<int>(std::floor(gy)), 0, g.n - 2);
    constexpr double TOLERANCE = 1e-6; // of a cell
    for (int r = std::max(0, r0 - 1); r <= std::min(g.n - 2, r0 + 1); ++r) {
        for (int c = std::max(0, c0 - 1); c <= std::min(g.n - 2, c0 + 1); ++c) {
            for (const bool north_west : {true, false}) {
                const auto [a, b, d] = triangle(g, c, r, north_west);
                const Vec3 e1 = b - a;
                const Vec3 e2 = d - a;
                const double a11 = dot(e1, e1);
                const double a12 = dot(e1, e2);
                const double a22 = dot(e2, e2);
                const double det = a11 * a22 - a12 * a12;
                std::array<std::array<double, 2>, N> out{};
                bool all = true;
                for (std::size_t k = 0; k < N && all; ++k) {
                    const Vec3 q = points[k] - a;
                    const double b1 = dot(e1, q);
                    const double b2 = dot(e2, q);
                    const double u = (b1 * a22 - b2 * a12) / det; // towards b (south)
                    const double v = (a11 * b2 - a12 * b1) / det; // towards d
                    const double off = norm(q - e1 * u - e2 * v);
                    all = u >= -TOLERANCE && v >= -TOLERANCE && u + v <= 1.0 + TOLERANCE &&
                          off < 1e-3;
                    // In the north-west half b is (c, r + 1) and d (c + 1, r); in the other
                    // a is (c + 1, r), b (c, r + 1) and d (c + 1, r + 1)
                    out[k] =
                        north_west ? std::array{c + v, r + u} : std::array{c + 1.0 - u, r + u + v};
                }
                if (all) {
                    return out;
                }
            }
        }
    }
    return std::nullopt;
}

struct Piece {
    Vec3 a;
    Vec3 b;
    float dist_a = 0.0f;
    float dist_b = 0.0f;
    std::array<float, gd::LINE_INSTANCE_FLOATS> raw{};
};

/// drape_lines' rows: 'B' a BLANK_ROW, 'S' a SEAM_ROW, 'P' a piece (in pieces).
struct Rows {
    std::string kinds;
    std::vector<Piece> pieces;
};

Rows read_rows(const gdr::DrapedLines& d) {
    Rows out;
    REQUIRE(d.rows.size() % gd::LINE_INSTANCE_FLOATS == 0);
    for (std::size_t i = 0; i < d.rows.size(); i += gd::LINE_INSTANCE_FLOATS) {
        const float* row = d.rows.data() + i;
        if (row[0] == gdr::BLANK_ROW) {
            out.kinds += 'B';
            continue;
        }
        if (row[0] == gdr::SEAM_ROW) {
            out.kinds += 'S';
            continue;
        }
        out.kinds += 'P';
        Piece p;
        const auto join = [](float high, float low) {
            return static_cast<double>(high) + static_cast<double>(low);
        };
        p.a = {join(row[0], row[3]), join(row[1], row[4]), join(row[2], row[5])};
        p.b = {join(row[6], row[9]), join(row[7], row[10]), join(row[8], row[11])};
        p.dist_a = row[12];
        p.dist_b = row[13];
        std::copy(row, row + gd::LINE_INSTANCE_FLOATS, p.raw.begin());
        out.pieces.push_back(p);
    }
    return out;
}

/// Each piece on the grid and in one of its triangles; in each run of pieces (between
/// markers) each piece begins where the one before ends, to the bit, and the distances go
/// on.
void check_pieces(const gt::TerrainGrid& g, const Rows& rows) {
    std::size_t k = 0;
    bool after_piece = false;
    for (const char kind : rows.kinds) {
        if (kind != 'P') {
            after_piece = false;
            continue;
        }
        const Piece& p = rows.pieces[k];
        CHECK(off_surface(g, p.a) < 1e-4);
        CHECK(off_surface(g, p.b) < 1e-4);
        CHECK(in_one_triangle(g, std::array{p.a, p.b}).has_value());
        CHECK(p.dist_b >= p.dist_a);
        if (after_piece) {
            const Piece& before = rows.pieces[k - 1];
            CHECK(std::equal(before.raw.begin() + 6, before.raw.begin() + 12, p.raw.begin()));
            CHECK(before.dist_b == p.dist_a);
        }
        after_piece = true;
        ++k;
    }
}

gdr::GroundFill fill_of(const std::vector<std::array<double, 2>>& corners) {
    std::vector<Vec3> points;
    for (const auto& [lon, lat] : corners) {
        points.push_back(gm::geodetic_to_ecef_scalar(lon, lat, 0.0));
    }
    std::vector<std::array<std::uint32_t, 3>> triangles;
    for (std::uint32_t k = 0; k + 2 < points.size(); k += 3) {
        triangles.push_back({k, k + 1, k + 2});
    }
    return gdr::ground_fill(points, triangles);
}

double area_xy(const std::array<std::array<double, 2>, 3>& t) {
    return 0.5 * std::abs((t[1][0] - t[0][0]) * (t[2][1] - t[0][1]) -
                          (t[2][0] - t[0][0]) * (t[1][1] - t[0][1]));
}

/// The area of a draped mesh's triangles in grid cells, each in one of the grid's
/// triangles (checked); and the least grid x of their corners.
std::array<double, 2> area_and_west(const gt::TerrainGrid& g, const gdr::DrapedMesh& d) {
    double area = 0.0;
    double west = 1e300;
    for (const auto& tri : d.triangles) {
        const auto xy =
            in_one_triangle(g, std::array{d.points[tri[0]], d.points[tri[1]], d.points[tri[2]]});
        CHECK(xy.has_value());
        if (xy) {
            area += area_xy(*xy);
            for (const auto& corner : *xy) {
                west = std::min(west, corner[0]);
            }
        }
    }
    return {area, west};
}

std::shared_ptr<gc::ChunkedSet> part(const std::vector<go::Part>& parts, const std::string& role) {
    for (const go::Part& p : parts) {
        if (p.set->set_id.second == role) {
            return p.set;
        }
    }
    return nullptr;
}

double lowest(std::span<const Vec3> points) {
    double low = 1e300;
    for (const Vec3& p : points) {
        low = std::min(low, gm::point_to_geodetic(p).height);
    }
    return low;
}

} // namespace

TEST_CASE("terrain grid: the surface drawn, in the planes of the mesh's triangles") {
    const Area t = surface_tile(7, 135, 21); // 9.8 to 11.3 E, 59.1 to 60.5 N
    const gt::TerrainGrid g = grid_of(t);
    const int n = g.n;
    REQUIRE(n == gt::GRID);
    CHECK(g.grid_x(t.west) == 0.0);
    CHECK(g.grid_x(t.east) == n - 1.0);
    CHECK(g.grid_y(t.north) == 0.0);
    CHECK(g.grid_y(t.south) == n - 1.0);
    CHECK(g.skirt >= 50.0);
    // Row 0 the north edge, from the west; at the heights
    const gm::Geodetic corner = gm::point_to_geodetic(g.vertex(0));
    CHECK(corner.lon == doctest::Approx(t.west).epsilon(1e-7)); // float32 offsets: mm
    CHECK(corner.lat == doctest::Approx(t.north).epsilon(1e-7));
    CHECK(corner.height == doctest::Approx(hills(t.west, t.north)).epsilon(1e-5));
    // At the vertices, the vertices (the last row and column too)
    for (int r = 0; r < n; r += 4) {
        for (int c = 0; c < n; c += 4) {
            const gt::GroundPoint p = g.at(c, r);
            CHECK(norm(p.point - g.vertex(static_cast<std::size_t>(r * n + c))) < 1e-6);
            CHECK(norm(p.normal) == doctest::Approx(1.0).epsilon(1e-9));
        }
    }
    CHECK(norm(g.at(n - 1, n - 1).point - g.vertex(static_cast<std::size_t>(n * n - 1))) < 1e-6);
    // Inside a cell: the triangle that holds the point, in its plane. On the diagonal both
    // halves give the same point.
    const std::array<std::array<double, 2>, 3> inside = {{{0.2, 0.3}, {0.7, 0.6}, {0.45, 0.5}}};
    for (int r = 0; r < n - 1; r += 5) {
        for (int c = 0; c < n - 1; c += 3) {
            for (const auto& [u, v] : inside) {
                const double x = c + u;
                const double y = r + v;
                const bool north_west = u + v <= 1.0;
                const gt::GroundPoint p = g.at(x, y);
                CHECK(norm(p.point - g.on_triangle(x, y, c, r, north_west).point) == 0.0);
                const auto [a, b, d] = triangle(g, c, r, north_west);
                CHECK(std::abs(dot(p.point - a, gm::normalize(cross(b - a, d - a)))) < 1e-5);
            }
            for (const double u : {0.0, 0.25, 0.5, 1.0}) {
                const double x = c + u;
                const double y = r + 1.0 - u;
                CHECK(norm(g.on_triangle(x, y, c, r, true).point -
                           g.on_triangle(x, y, c, r, false).point) < 1e-6);
            }
        }
    }
    // Outside the tile: clamped to it
    CHECK(norm(g.at(-3.0, -2.0).point - g.vertex(0)) < 1e-6);
}

TEST_CASE(
    "draped lines: cut at the triangles and placed on them, joined, flat at the tile's edges") {
    const Area t = surface_tile(7, 135, 21);
    const gt::TerrainGrid g = grid_of(t);
    // A line into the tile from the west, bending inside, out through the east edge; then a
    // short line wholly inside
    const std::vector<double> lons = {9.5, 10.4, 10.9, 11.6, 10.2, 10.3};
    const std::vector<double> lats = {59.4, 59.9, 60.2, 60.3, 60.1, 60.0};
    const std::vector<std::size_t> first = {0, 1, 2, 4};
    const std::vector<double> dist_a = {0.0, 100.0, 200.0, 0.0};
    const std::vector<double> dist_b = {100.0, 200.0, 300.0, 50.0};
    const gdr::GroundLines lines = gdr::ground_lines(lons, lats, first, dist_a, dist_b);
    CHECK(lines.joined == std::vector<std::uint8_t>{0, 1, 1, 0});
    const gdr::DrapedLines d = gdr::drape_lines(g, lines);
    const Rows rows = read_rows(d);
    CHECK(d.count == static_cast<int>(rows.kinds.size()) - 2);
    // The first row blank; the first line from the west edge (flat) to the east edge
    // (flat); the second from its start (square) to its end (square)
    const std::size_t seam = rows.kinds.find('S', 2);
    REQUIRE(seam != std::string::npos);
    CHECK(rows.kinds.substr(0, 2) == "BS");
    CHECK(rows.kinds.substr(2, seam - 2) == std::string(seam - 2, 'P'));
    CHECK(rows.kinds.substr(seam, 2) == "SB");
    CHECK(rows.kinds.back() == 'B');
    const std::size_t second = rows.kinds.size() - seam - 3; // the second line's pieces
    CHECK(rows.kinds.substr(seam + 2, second) == std::string(second, 'P'));
    // Cut at every grid line and diagonal crossed: more pieces than segments
    CHECK(seam - 2 > 20);
    CHECK(second >= 3);
    check_pieces(g, rows);
    // The distances: from where the line comes in to where it goes out, then the second
    const Piece& in = rows.pieces.front();
    const Piece& out = rows.pieces[seam - 3];
    CHECK(in.dist_a > 0.0f);
    CHECK(out.dist_b < 300.0f);
    CHECK(rows.pieces[seam - 2].dist_a == 0.0f);
    CHECK(rows.pieces.back().dist_b == 50.0f);
    // The ends: at the tile's edges, and at the second line's own ends
    const auto exact = [&](Vec3 p) {
        return in_one_triangle(g, std::array{p}).value()[0];
    };
    CHECK(std::abs(exact(in.a)[0]) < 1e-9);
    CHECK(std::abs(exact(out.b)[0] - (g.n - 1.0)) < 1e-9);
    const auto end = exact(rows.pieces.back().b);
    CHECK(end[0] == doctest::Approx(g.grid_x(10.3)).epsilon(1e-9));
    CHECK(end[1] == doctest::Approx(g.grid_y(60.0)).epsilon(1e-9));
    // A line without measures: 0 for them
    for (const Piece& p : rows.pieces) {
        CHECK(std::all_of(p.raw.begin() + 14, p.raw.end(), [](float v) { return v == 0.0f; }));
    }

    // With measures (seconds of a day in 2023, say): each piece's go along it as its
    // segment's do, a join's the same on both sides, to the bit, and the line's last its own
    const std::vector<double> measures = {1.7e9,         1.7e9 + 60.0,  1.7e9 + 90.5,
                                          1.7e9 + 150.0, 1.7e9 + 200.0, 1.7e9 + 200.25};
    const gdr::GroundLines measured =
        gdr::ground_lines(lons, lats, first, dist_a, dist_b, measures);
    const Rows timed = read_rows(gdr::drape_lines(g, measured));
    REQUIRE(timed.kinds == rows.kinds);
    const auto measure = [](float high, float low) {
        return static_cast<double>(high) + static_cast<double>(low);
    };
    for (const Piece& p : timed.pieces) {
        CHECK(measure(p.raw[16], p.raw[17]) >= measure(p.raw[14], p.raw[15]));
    }
    // Where the line comes in at the tile's west edge: along its first segment, linear in
    // longitude as the pieces are cut
    const double f = (t.west - lons[0]) / (lons[1] - lons[0]);
    CHECK(std::abs(measure(timed.pieces[0].raw[14], timed.pieces[0].raw[15]) -
                   (measures[0] + f * (measures[1] - measures[0]))) < 1e-4);
    std::size_t k = 0;
    for (std::size_t r = 1; r + 1 < timed.kinds.size(); ++r) {
        if (timed.kinds[r] == 'P' && timed.kinds[r - 1] == 'P') {
            const Piece& before = timed.pieces[k - 1];
            const Piece& p = timed.pieces[k];
            CHECK(std::equal(before.raw.begin() + 16, before.raw.end(), p.raw.begin() + 14));
        }
        k += timed.kinds[r] == 'P' ? 1 : 0;
    }
    CHECK(measure(timed.pieces.back().raw[16], timed.pieces.back().raw[17]) == 1.7e9 + 200.25);

    // Nothing in the tile: no rows
    const std::vector<double> far_lons = {20.0, 21.0};
    const std::vector<double> far_lats = {10.0, 11.0};
    const std::vector<std::size_t> far_first = {0};
    const std::vector<double> zero = {0.0};
    const std::vector<double> one = {1.0};
    const gdr::DrapedLines none =
        gdr::drape_lines(g, gdr::ground_lines(far_lons, far_lats, far_first, zero, one));
    CHECK(none.rows.empty());
    CHECK(none.count == 0);
}

TEST_CASE("draped lines: across 180 degrees, the two tiles' pieces meet") {
    const Area west_of = surface_tile(7, 255, 21); // to 180
    const Area east_of = surface_tile(7, 0, 21);   // from -180
    REQUIRE(west_of.east == 180.0);
    REQUIRE(east_of.west == -180.0);
    const gt::TerrainGrid a = grid_of(west_of);
    const gt::TerrainGrid b = grid_of(east_of);
    const std::vector<double> lons = {179.5, -179.5};
    const std::vector<double> lats = {59.8, 59.9};
    const std::vector<std::size_t> first = {0};
    const std::vector<double> dist_a = {0.0};
    const std::vector<double> dist_b = {1000.0};
    const gdr::GroundLines lines = gdr::ground_lines(lons, lats, first, dist_a, dist_b);
    CHECK(lines.lon_b[0] == 180.5);
    const Rows ra = read_rows(gdr::drape_lines(a, lines));
    const Rows rb = read_rows(gdr::drape_lines(b, lines));
    REQUIRE_FALSE(ra.pieces.empty());
    REQUIRE_FALSE(rb.pieces.empty());
    // From the line's start to the edge, and from the edge to its end
    CHECK(ra.kinds.substr(0, 2) == "BB");
    CHECK(ra.kinds.back() == 'S');
    CHECK(rb.kinds.substr(0, 2) == "BS");
    CHECK(rb.kinds.back() == 'B');
    check_pieces(a, ra);
    check_pieces(b, rb);
    const Piece& last = ra.pieces.back();
    const Piece& next = rb.pieces.front();
    CHECK(norm(last.b - next.a) < 0.02); // two meshes' float32 offsets
    CHECK(last.dist_b == next.dist_a);
    CHECK(gm::point_to_geodetic(last.b).lat == doctest::Approx(59.85).epsilon(1e-7));
}

TEST_CASE("draped fills: a tile covered is its mesh; a part is clipped; skirts on the sides") {
    const Area t = surface_tile(7, 135, 21);
    const gt::TerrainGrid g = grid_of(t);
    const int n = g.n;
    const double w = (t.east - t.west) / (n - 1); // degrees a cell
    const double h = (t.north - t.south) / (n - 1);

    SUBCASE("covered: the mesh's own triangles and vertices") {
        const gdr::GroundFill fill = fill_of({{t.west - 1.0, t.south - 1.0},
                                              {t.west + 5.0, t.south - 1.0},
                                              {t.west - 1.0, t.south + 5.0}});
        REQUIRE(fill.size() == 1u);
        const gdr::DrapedMesh d = gdr::drape_fill(g, fill);
        CHECK(d.triangles.size() == static_cast<std::size_t>(2 * (n - 1) * (n - 1)));
        CHECK(d.points.size() == static_cast<std::size_t>(n * n + 8 * (n - 1)));
        CHECK(d.normals.size() == d.points.size());
        // The same triangles as build_indices, on the grid's vertices to the bit
        std::set<std::array<std::size_t, 3>> expected;
        for (int r = 0; r + 1 < n; ++r) {
            for (int c = 0; c + 1 < n; ++c) {
                const auto i0 = static_cast<std::size_t>(r * n + c);
                const std::size_t i2 = i0 + static_cast<std::size_t>(n);
                std::array<std::size_t, 3> a = {i0, i2, i0 + 1};
                std::array<std::size_t, 3> b = {i0 + 1, i2, i2 + 1};
                std::sort(a.begin(), a.end());
                std::sort(b.begin(), b.end());
                expected.insert(a);
                expected.insert(b);
            }
        }
        std::set<std::array<std::size_t, 3>> got;
        for (const auto& tri : d.triangles) {
            std::array<std::size_t, 3> at{};
            for (std::size_t k = 0; k < 3; ++k) {
                const Vec3 p = d.points[tri[k]];
                const auto [x, y] = grid_xy(g, p);
                const auto i = static_cast<std::size_t>(std::lround(y) * n + std::lround(x));
                CHECK(norm(p - g.vertex(i)) == 0.0);
                at[k] = i;
            }
            std::sort(at.begin(), at.end());
            got.insert(at);
        }
        CHECK(got == expected);
        // Each side's skirt: two triangles below each edge of the side, skirt deep
        for (int side = 0; side < 4; ++side) {
            const auto& skirt = d.skirts[static_cast<std::size_t>(side)];
            CHECK(skirt.size() == static_cast<std::size_t>(2 * (n - 1)));
            for (std::size_t k = 0; k + 1 < skirt.size(); k += 2) {
                const auto [a, b, b_below] = skirt[k];
                const auto [a2, b_below2, a_below] = skirt[k + 1];
                CHECK(a2 == a);
                CHECK(b_below2 == b_below);
                for (const auto& [top, bottom] : {std::array{a, a_below}, std::array{b, b_below}}) {
                    const Vec3 down = d.points[top] - d.points[bottom];
                    CHECK(norm(down) == doctest::Approx(g.skirt).epsilon(1e-9));
                    CHECK(gm::point_to_geodetic(d.points[bottom]).height <
                          gm::point_to_geodetic(d.points[top]).height - 0.99 * g.skirt);
                    const auto [x, y] = grid_xy(g, d.points[top]);
                    const double on_side = side == gt::SIDE_NORTH   ? y
                                           : side == gt::SIDE_SOUTH ? y - (n - 1)
                                           : side == gt::SIDE_WEST  ? x
                                                                    : x - (n - 1);
                    CHECK(std::abs(on_side) < 1e-4);
                }
            }
        }
    }

    SUBCASE("in part: clipped at the triangles and the west edge, the area kept") {
        // In grid cells: corners (-4, 10), (12, 10), (-4, 26); 72 of its 128 in the tile
        const auto lon = [&](double x) {
            return t.west + x * w;
        };
        const auto lat = [&](double y) {
            return t.north - y * h;
        };
        const gdr::GroundFill fill =
            fill_of({{lon(-4.0), lat(10.0)}, {lon(12.0), lat(10.0)}, {lon(-4.0), lat(26.0)}});
        const gdr::DrapedMesh d = gdr::drape_fill(g, fill);
        const auto [area, west] = area_and_west(g, d);
        CHECK(area == doctest::Approx(72.0).epsilon(1e-9));
        CHECK(west > -1e-9);
        // A skirt on the west side only: below the twelve cells' edges there
        CHECK(d.skirts[gt::SIDE_WEST].size() == 24u);
        CHECK(d.skirts[gt::SIDE_EAST].empty());
        CHECK(d.skirts[gt::SIDE_NORTH].empty());
        CHECK(d.skirts[gt::SIDE_SOUTH].empty());
    }

    SUBCASE("inside: the area kept, no skirts") {
        const gdr::GroundFill fill = fill_of({{t.west + 3.3 * w, t.north - 4.6 * h},
                                              {t.west + 17.8 * w, t.north - 9.1 * h},
                                              {t.west + 8.2 * w, t.north - 21.7 * h}});
        const gdr::DrapedMesh d = gdr::drape_fill(g, fill);
        const double area = area_and_west(g, d)[0];
        CHECK(area ==
              doctest::Approx(area_xy({{{3.3, 4.6}, {17.8, 9.1}, {8.2, 21.7}}})).epsilon(1e-9));
        for (const auto& skirt : d.skirts) {
            CHECK(skirt.empty());
        }
    }

    SUBCASE("outside: nothing") {
        const gdr::DrapedMesh d =
            gdr::drape_fill(g, fill_of({{20.0, 10.0}, {21.0, 10.0}, {20.0, 11.0}}));
        CHECK(d.triangles.empty());
        CHECK(d.points.empty());
    }
}

TEST_CASE("draped fills: at the poles, the quadrilaterals they are in longitude and latitude") {
    // One corner at the pole: to the pole along the other corners' meridians
    const gdr::GroundFill pole = fill_of({{10.0, 89.0}, {20.0, 89.5}, {0.0, 90.0}});
    REQUIRE(pole.size() == 1u);
    REQUIRE(pole.lons.size() == 4u);
    CHECK(pole.lons[0] == doctest::Approx(10.0));
    CHECK(pole.lats[0] == doctest::Approx(89.0));
    CHECK(pole.lons[1] == doctest::Approx(20.0));
    CHECK(pole.lats[1] == doctest::Approx(89.5));
    CHECK(pole.lons[2] == doctest::Approx(20.0));
    CHECK(pole.lats[2] == 90.0);
    CHECK(pole.lons[3] == doctest::Approx(10.0));
    CHECK(pole.lats[3] == 90.0);
    // Round the pole: three, each from an edge to the pole
    const gdr::GroundFill round = fill_of({{0.0, 88.0}, {120.0, 88.0}, {240.0, 88.0}});
    CHECK(round.size() == 3u);
    CHECK(round.lons.size() == 12u);
    CHECK(std::count(round.lats.begin(), round.lats.end(), 90.0) == 6);
    // Along a pole (two corners there): no area, nothing
    CHECK(fill_of({{0.0, 90.0}, {50.0, 90.0}, {20.0, 80.0}}).size() == 0u);
    // A polar tile covered by a quadrilateral: its mesh, the triangles at the pole too
    const Area polar = surface_tile(7, 135, 0);
    REQUIRE(polar.north == 90.0);
    const gt::TerrainGrid g = grid_of(polar);
    const int n = g.n;
    const gdr::DrapedMesh d = gdr::drape_fill(g, fill_of({{polar.west - 1.0, polar.south - 0.5},
                                                          {polar.east + 1.0, polar.south - 0.5},
                                                          {0.0, 90.0}}));
    CHECK(d.triangles.size() == static_cast<std::size_t>(2 * (n - 1) * (n - 1)));
}

TEST_CASE("objects: walls, drop lines and a prism's walls reach down to the floor") {
    const double floor = -317.0;

    go::PointSetItem pins;
    pins.points = {{10.0, 60.0, 5000.0}, {11.0, 60.5, 0.0}};
    pins.drop_lines = true;
    CHECK(go::reaches_floor(pins));
    for (const double f : {0.0, floor}) {
        const auto drop =
            std::static_pointer_cast<gl::LineSet>(part(go::build_parts(pins, "p", f), "drop"));
        REQUIRE(static_cast<bool>(drop));
        CHECK(drop->low == f); // from the point in the air only
        CHECK(drop->high == 5000.0);
        CHECK(lowest(drop->points) == doctest::Approx(f).epsilon(1e-6));
    }

    go::ShapeItem route;
    route.rings = {{{10.0, 60.0, 1000.0}, {11.0, 60.5, 2000.0}}};
    route.extrude = true;
    CHECK(go::reaches_floor(route));
    const auto wall =
        std::static_pointer_cast<gmesh::MeshPart>(part(go::build_parts(route, "r", floor), "wall"));
    REQUIRE(static_cast<bool>(wall));
    CHECK(wall->low == floor);
    CHECK(lowest(wall->mesh_chunk(0).positions()) == doctest::Approx(floor).epsilon(1e-6));

    // A prism on the ground: its fill on the ground (draped), its walls and corner lines
    // from the floor
    go::ShapeItem prism;
    prism.rings = {{{10.0, 60.0, 0.0}, {10.5, 60.0, 0.0}, {10.5, 60.3, 0.0}, {10.0, 60.3, 0.0}}};
    prism.closed = true;
    prism.fill_colour = "#8000ff00";
    prism.top_altitude = 3000.0;
    prism.vertical_edges = true;
    CHECK(go::reaches_floor(prism));
    const std::vector<go::Part> parts = go::build_parts(prism, "q", floor);
    const auto fill = part(parts, "fill");
    REQUIRE(static_cast<bool>(fill));
    CHECK(fill->ground);
    CHECK(fill->low == 0.0);
    const auto walls = std::static_pointer_cast<gmesh::MeshPart>(part(parts, "walls"));
    REQUIRE(static_cast<bool>(walls));
    CHECK(walls->low == floor);
    CHECK(walls->high == 3000.0);
    CHECK(lowest(walls->mesh_chunk(0).positions()) == doctest::Approx(floor).epsilon(1e-6));
    const auto edges = std::static_pointer_cast<gl::LineSet>(part(parts, "edges"));
    REQUIRE(static_cast<bool>(edges));
    CHECK(edges->low == floor);
    // The floor of 0 is the ellipsoid, as before
    const auto flat_walls =
        std::static_pointer_cast<gmesh::MeshPart>(part(go::build_parts(prism, "q"), "walls"));
    CHECK(flat_walls->low == 0.0);

    // Nothing else reaches it
    go::ShapeItem line;
    line.rings = {{{10.0, 60.0, 0.0}, {11.0, 60.5, 0.0}}};
    CHECK_FALSE(go::reaches_floor(line));
    CHECK_FALSE(go::reaches_floor(go::LabelItem{}));
    CHECK_FALSE(go::reaches_floor(go::MeshItem{}));
    go::PointSetItem plain;
    plain.points = {{10.0, 60.0, 5000.0}};
    CHECK_FALSE(go::reaches_floor(plain));
}
