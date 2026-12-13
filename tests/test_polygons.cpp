// Polygon fills and prisms: tests/cases/polygons.json
// (area, no cracks, shapes and counts) and the kernels' own cases.

#include "case_runner.hpp"

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_polygons.hpp>
#include <mapglobe/core/py.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>

namespace {

namespace gm = mapglobe::globe_math;
namespace gp = mapglobe::globe_polygons;
namespace go = mapglobe::globe_objects;
using mapglobe::Vec3;
using Triangle = mapglobe::globe_meshes::Triangle;

/// Each undirected edge and how many triangles have it.
std::map<std::pair<std::uint32_t, std::uint32_t>, int>
edge_counts(const std::vector<Triangle>& triangles) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> counts;
    for (const Triangle& t : triangles) {
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = t[k];
            const std::uint32_t b = t[(k + 1) % 3];
            ++counts[{std::min(a, b), std::max(a, b)}];
        }
    }
    return counts;
}

/// The smallest angle of any triangle (degrees).
double smallest_angle(const std::vector<Vec3>& points, const std::vector<Triangle>& triangles) {
    double smallest = 180.0;
    for (const Triangle& t : triangles) {
        for (int k = 0; k < 3; ++k) {
            const Vec3 p = points[t[k]];
            const Vec3 a = points[t[(k + 1) % 3]] - p;
            const Vec3 b = points[t[(k + 2) % 3]] - p;
            const double c = std::clamp(dot(a, b) / (norm(a) * norm(b)), -1.0, 1.0);
            smallest = std::min(smallest, std::acos(c) * 180.0 / std::numbers::pi);
        }
    }
    return smallest;
}

go::RingArrays circle(double radius, int count, double alt) {
    go::Ring ring;
    for (int k = 0; k < count; ++k) {
        const double t = 2.0 * std::numbers::pi * k / count;
        ring.push_back({15.0 + radius * std::cos(t) / std::cos(68.0 * std::numbers::pi / 180.0),
                        68.0 + radius * std::sin(t), alt});
    }
    const std::vector<go::Ring> rings = {ring};
    return go::ring_arrays(rings, true);
}

std::vector<gm::Geodetic> geodetic(const std::vector<Vec3>& points) {
    return gm::ecef_to_geodetic(points);
}

} // namespace

TEST_CASE("polygons: the quality cases of polygons.json") {
    const cases::json document = cases::load("polygons");
    for (const cases::json& c : document["cases"]) {
        const std::string name = c["name"].get<std::string>();
        CAPTURE(name);
        const std::vector<go::Ring> rings = cases::rings_of(c["rings"]);
        const go::RingArrays r = go::ring_arrays(rings, true);
        const gp::PolygonMesh mesh =
            gp::polygon_mesh(r.lons, r.lats, r.alts, r.starts, "geodesic", 0.1);
        const std::vector<gm::Geodetic> g = geodetic(mesh.points);
        std::vector<double> lon;
        std::vector<double> lat;
        double h_min = INFINITY;
        double h_max = -INFINITY;
        for (const gm::Geodetic& p : g) {
            lon.push_back(p.lon);
            lat.push_back(p.lat);
            h_min = std::min(h_min, p.height);
            h_max = std::max(h_max, p.height);
        }
        const double zero[1] = {0.0};
        const std::vector<Vec3> flat = gm::geodetic_to_ecef(lon, lat, zero);
        const double area = gp::triangle_area(flat, mesh.triangles);
        CHECK(std::abs(area / c["area"].get<double>() - 1.0) <= 1e-4);
        CHECK(mesh.triangles.size() <= c["max_triangles"].get<std::size_t>());
        CHECK(smallest_angle(flat, mesh.triangles) >= c["min_angle"].get<double>());
        // No cracks: an edge has two triangles, or one on a ring (each densified ring
        // segment is one edge).
        int most = 0;
        std::size_t single = 0;
        for (const auto& [edge, count] : edge_counts(mesh.triangles)) {
            most = std::max(most, count);
            single += count == 1 ? 1 : 0;
        }
        CHECK(most == 2);
        CHECK(single == mesh.rings.lons.size() - mesh.rings.starts.size());
        // The ring points are mesh points, for outlines and walls to meet the fill.
        for (std::size_t i = 0; i < mesh.ring_points.size(); ++i) {
            REQUIRE(std::abs(lat[static_cast<std::size_t>(mesh.ring_points[i])] -
                             mesh.rings.lats[i]) <= 1e-9);
        }
        // Lifted by the sag, never under the fill's height.
        CHECK(h_min >= -1e-6);
        CHECK(h_max < 100.0);
    }
}

TEST_CASE("polygons: heights and a prism's top") {
    const go::RingArrays r = circle(1.0, 72, 1000.0);
    const gp::PolygonMesh mesh =
        gp::polygon_mesh(r.lons, r.lats, r.alts, r.starts, "geodesic", 0.1, 3000.0);
    REQUIRE(mesh.top_points);
    REQUIRE(mesh.top_points->size() == mesh.points.size());
    const std::vector<gm::Geodetic> bottom = geodetic(mesh.points);
    const std::vector<gm::Geodetic> top = geodetic(*mesh.top_points);
    for (std::size_t i = 0; i < mesh.points.size(); ++i) {
        REQUIRE(std::abs(mesh.heights[i] - 1000.0) <= 1e-7 * 1000.0);
        const double lift = bottom[i].height - 1000.0;
        REQUIRE(lift >= -1e-6);
        REQUIRE(std::abs((top[i].height - 3000.0) - lift) <= 1e-6 + 1e-7 * std::abs(lift));
    }
}

TEST_CASE("polygons: heights that differ run linearly") {
    go::RingArrays r = circle(0.3, 72, 0.0);
    const std::size_t n = r.alts.size();
    for (std::size_t k = 0; k < n; ++k) {
        // np.linspace(0, 2 pi, n): the last repeats the first
        r.alts[k] = 1000.0 + 500.0 * std::sin(2.0 * std::numbers::pi * static_cast<double>(k) /
                                              static_cast<double>(n - 1));
    }
    r.alts[n - 1] = r.alts[0];
    const gp::PolygonMesh mesh =
        gp::polygon_mesh(r.lons, r.lats, r.alts, r.starts, "geodesic", 0.1);
    const auto [lo, hi] = std::minmax_element(r.alts.begin(), r.alts.end());
    for (double h : mesh.heights) {
        REQUIRE(h >= *lo - 1e-6);
        REQUIRE(h <= *hi + 1e-6);
    }
}

TEST_CASE("polygons: straight is flat between the points") {
    const go::RingArrays r = circle(1.0, 12, 500.0);
    const gp::PolygonMesh mesh =
        gp::polygon_mesh(r.lons, r.lats, r.alts, r.starts, "straight", 0.1);
    CHECK(mesh.points.size() == 12); // no new points
    CHECK(mesh.triangles.size() == 10);
    for (const gm::Geodetic& g : geodetic(mesh.points)) {
        CHECK(std::abs(g.height - 500.0) <= 1e-6);
    }
}

TEST_CASE("polygons: too large is refused") {
    const std::vector<go::Ring> rings = {{{0, -60, 0}, {170, -60, 0}, {170, 60, 0}, {0, 60, 0}}};
    const go::RingArrays r = go::ring_arrays(rings, true); // corners 87 degrees out
    CHECK_THROWS_AS(gp::polygon_mesh(r.lons, r.lats, r.alts, r.starts, "geodesic", 0.1),
                    std::invalid_argument);
}

TEST_CASE("polygons: split_at_points closes T-junctions") {
    // A square split in two on one side, and one triangle on the other side whose edge
    // runs through the middle point: it is fanned through that point.
    const std::vector<gp::XY> xy = {{0.0, 0.0}, {2.0, 0.0}, {1.0, 0.0}, {1.0, 1.0}, {1.0, -1.0}};
    const std::vector<gp::Tri> triangles = {{0, 2, 3}, {2, 1, 3}, {1, 0, 4}};
    const std::vector<gp::Index> points = {0, 1, 2, 3, 4};
    const std::vector<gp::Tri> fixed = gp::split_at_points(xy, triangles, points);
    CHECK(fixed.size() == 4);
    for (const gp::Tri& t : fixed) {
        for (int k = 0; k < 3; ++k) {
            const auto a = std::min(t[k], t[(k + 1) % 3]);
            const auto b = std::max(t[k], t[(k + 1) % 3]);
            CHECK_FALSE((a == 0 && b == 1));
        }
        CHECK(gp::orientation(xy[t[0]], xy[t[1]], xy[t[2]]) != 0.0);
    }
}

TEST_CASE("polygons: grid cells keep away from the rings") {
    const std::vector<gp::XY> ring = {{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}, {0.0, 10.0}};
    const std::vector<gp::Index> starts = {0};
    const std::vector<gp::Index> ends = {4};
    const std::vector<gp::Index> following = gp::following_points(4, starts, ends);
    const gp::Cells inside = gp::inside_cells(ring, following, -0.5, -0.5, 1.0, 12, 12);
    CHECK(inside.count() == 100);
    const gp::Cells near = gp::near_ring_cells(ring, following, -0.5, -0.5, 1.0, 12, 12);
    // The rings run through the cells with centres 0 and 10, and their neighbours go too:
    // the cells with centres 2 to 8 are left.
    gp::Index left = 0;
    for (std::size_t k = 0; k < inside.on.size(); ++k) {
        left += inside.on[k] && !near.on[k] ? 1 : 0;
    }
    CHECK(left == 49);
}

TEST_CASE("polygons: no cells touching at a corner only") {
    gp::Cells cells(4, 4);
    cells.set(1, 1, true);
    cells.set(2, 2, true);
    CHECK(gp::without_pinches(cells).count() == 1);
    gp::Cells block(4, 5); // 2 x 3 cells with a margin of one
    for (gp::Index j = 1; j <= 2; ++j) {
        for (gp::Index i = 1; i <= 3; ++i) {
            block.set(j, i, true);
        }
    }
    const auto loops = gp::cell_outlines(block);
    REQUIRE(loops.size() == 1);
    CHECK(loops[0].size() == 10); // around 2 x 3 cells
}
