// The cone: its frame set by a target
// or a direction, the surfaces of its four shapes (closed, their normals out), its edges, its
// footprint on the Earth, and the ConeItem. The pictures are made with
// mapglobe_snapshot --shapes.

#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_volumes.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace gl = mapglobe::globe_lines;
namespace gm = mapglobe::globe_math;
namespace gmesh = mapglobe::globe_meshes;
namespace go = mapglobe::globe_objects;
namespace gvol = mapglobe::globe_volumes;
using mapglobe::Vec3;

constexpr double DEG = std::numbers::pi / 180.0;

void check_close(Vec3 a, Vec3 b, double tolerance = 1e-12) {
    CHECK(norm(a - b) < tolerance);
}

/// The point is in the cone (a reference, written apart from globe_volumes).
bool inside(const gvol::Frame& f, const gvol::Cone& c, Vec3 p) {
    const Vec3 v = p - f.origin;
    const double distance = norm(v);
    if (distance < c.min_range || distance > c.range) {
        return false;
    }
    const double x = dot(v, f.right) / distance;
    const double y = dot(v, f.front) / distance;
    const double z = dot(v, f.up) / distance;
    if (c.shape == "circle") {
        return std::acos(std::clamp(y, -1.0, 1.0)) <= c.half_angles[0] * DEG;
    }
    if (c.shape == "ellipse" || c.shape == "rectangle") {
        if (y <= 0.0) {
            return false;
        }
        const double u = x / y / std::tan(c.half_angles[0] * DEG);
        const double w = z / y / std::tan(c.half_angles[1] * DEG);
        return c.shape == "ellipse" ? u * u + w * w <= 1.0
                                    : std::abs(u) <= 1.0 && std::abs(w) <= 1.0;
    }
    const double elevation = std::asin(std::clamp(z, -1.0, 1.0)) / DEG;
    if (elevation < c.elevations[0] || elevation > c.elevations[1]) {
        return false;
    }
    double span = std::fmod(c.azimuths[1] - c.azimuths[0], 360.0);
    span = span <= 0.0 ? span + 360.0 : span;
    const double azimuth = std::atan2(x, y) / DEG;
    return span >= 360.0 || std::fmod(azimuth - c.azimuths[0] + 720.0, 360.0) <= span;
}

/// Each edge of the surface (its ends found by place, to a millimetre) is one of exactly two
/// triangles: the surface is closed.
bool closed(const gvol::Surface& s) {
    std::vector<Vec3> places;
    std::vector<std::size_t> place_of;
    for (const Vec3& p : s.points) {
        std::size_t k = 0;
        while (k < places.size() && norm(places[k] - p) > 1e-3) {
            ++k;
        }
        if (k == places.size()) {
            places.push_back(p);
        }
        place_of.push_back(k);
    }
    std::map<std::pair<std::size_t, std::size_t>, int> uses;
    for (const gmesh::Triangle& t : s.triangles) {
        for (int e = 0; e < 3; ++e) {
            std::size_t a = place_of[t[e]];
            std::size_t b = place_of[t[(e + 1) % 3]];
            if (a != b) {
                ++uses[{std::min(a, b), std::max(a, b)}];
            }
        }
    }
    return std::all_of(uses.begin(), uses.end(), [](const auto& u) { return u.second == 2; });
}

/// A point east and north of a place (metres) in its tangent plane.
std::pair<double, double> local(const gvol::Frame& at, Vec3 p) {
    const gm::Geodetic g = gm::point_to_geodetic(at.origin);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const Vec3 ground = gm::geodetic_point(g.lon, g.lat, 0.0);
    return {dot(p - ground, enu.east), dot(p - ground, enu.north)};
}

/// (east, north) is inside the rings, even-odd, in the tangent plane at the frame's place.
bool covered(const gvol::Frame& at, const std::vector<std::vector<Vec3>>& rings, double east,
             double north) {
    bool in = false;
    for (const std::vector<Vec3>& ring : rings) {
        for (std::size_t i = 0; i + 1 < ring.size(); ++i) {
            const auto [x0, y0] = local(at, ring[i]);
            const auto [x1, y1] = local(at, ring[i + 1]);
            if ((y0 > north) != (y1 > north) && east < x0 + (north - y0) * (x1 - x0) / (y1 - y0)) {
                in = !in;
            }
        }
    }
    return in;
}

/// The least and the most distance (metres, on the ellipsoid) of the rings' points from the
/// place under the frame.
std::pair<double, double> reach(const gvol::Frame& at, const std::vector<Vec3>& ring) {
    const gm::Geodetic g = gm::point_to_geodetic(at.origin);
    double least = 1e30;
    double most = 0.0;
    for (const Vec3& p : ring) {
        const gm::Geodetic q = gm::point_to_geodetic(p);
        const double d = gl::wgs84_inverse(g.lon, g.lat, q.lon, q.lat).distance;
        least = std::min(least, d);
        most = std::max(most, d);
    }
    return {least, most};
}

gvol::Cone cone_shaped(const std::string& shape) {
    gvol::Cone c;
    c.shape = shape;
    c.range = 10000.0;
    if (shape == "circle") {
        c.half_angles = {30.0, 30.0};
    } else if (shape == "ellipse") {
        c.half_angles = {35.0, 15.0};
    } else if (shape == "rectangle") {
        c.half_angles = {25.0, 12.0};
    } else {
        c.azimuths = {-40.0, 50.0};
        c.elevations = {-10.0, 35.0};
    }
    return c;
}

} // namespace

TEST_CASE("cones: a frame along a direction, as local_frame's for the same front") {
    const gvol::Frame turned = gvol::local_frame(15.0, 68.0, 3000.0, 30.0, 20.0, 10.0);
    const gvol::Frame along = gvol::frame_along(turned.origin, turned.front * 5.0, 10.0);
    check_close(along.origin, turned.origin);
    check_close(along.front, turned.front);
    check_close(along.right, turned.right);
    check_close(along.up, turned.up);
    // Straight up: the right side east, the top facing south
    const gm::Enu enu = gm::enu_axes(15.0, 68.0);
    const gvol::Frame up = gvol::frame_along(turned.origin, enu.up, 0.0);
    check_close(up.right, enu.east);
    check_close(up.up, -enu.north);
}

TEST_CASE("cones: the surfaces of the four shapes, closed, their normals out") {
    const gvol::Frame apex = gvol::local_frame(15.0, 68.0, 2000.0, 40.0, 15.0, 20.0);
    for (const char* shape : gvol::CONE_SHAPES) {
        for (const double min_range : {0.0, 3000.0}) {
            CAPTURE(shape);
            CAPTURE(min_range);
            gvol::Cone c = cone_shaped(shape);
            c.min_range = min_range;
            const gvol::Surface s = gvol::cone_surface(apex, c);
            REQUIRE(s.normals.size() == s.points.size());
            CHECK(closed(s));
            for (std::size_t i = 0; i < s.points.size(); ++i) {
                const double d = norm(s.points[i] - apex.origin);
                CHECK(d >= min_range - 1e-6);
                CHECK(d <= c.range + 1e-6);
                CHECK(norm(s.normals[i]) == doctest::Approx(1.0));
            }
            // Just inside each triangle is in the cone, and just outside is not
            int wrong = 0;
            for (const gmesh::Triangle& t : s.triangles) {
                const Vec3 centre = (s.points[t[0]] + s.points[t[1]] + s.points[t[2]]) / 3.0;
                const Vec3 out = gm::normalize(s.normals[t[0]] + s.normals[t[1]] + s.normals[t[2]]);
                if (!inside(apex, c, centre - out * 20.0) || inside(apex, c, centre + out * 20.0)) {
                    ++wrong;
                }
            }
            CHECK(wrong == 0);
        }
    }
    // A sector all round, up to the zenith, with a minimum range: a dome with a hollow
    gvol::Cone dome = cone_shaped("sector");
    dome.azimuths = {0.0, 0.0};
    dome.elevations = {0.0, 90.0};
    dome.min_range = 2000.0;
    const gvol::Surface s = gvol::cone_surface(gvol::local_frame(15.0, 68.0, 0.0), dome);
    CHECK(closed(s));
    CHECK_THROWS_AS(gvol::cone_surface(apex, gvol::Cone{"square"}), std::invalid_argument);
}

TEST_CASE("cones: their edges") {
    const gvol::Frame apex = gvol::local_frame(15.0, 68.0, 2000.0, 40.0, 15.0, 20.0);
    gvol::Cone c = cone_shaped("circle");
    // The rim and four lines from the apex, the first towards the right
    auto edges = gvol::cone_edges(apex, c, 4);
    REQUIRE(edges.size() == 5);
    CHECK(edges[0].size() == gvol::CONE_POINTS + 1);
    check_close(edges[0].front(), edges[0].back());
    for (const Vec3& p : edges[0]) {
        CHECK(norm(p - apex.origin) == doctest::Approx(c.range));
    }
    check_close(edges[1][0], apex.origin);
    check_close(edges[1][1],
                apex.at(c.range * std::sin(30.0 * DEG), c.range * std::cos(30.0 * DEG), 0.0), 1e-6);
    // With a minimum range: two rims, the lines from there
    c.min_range = 1000.0;
    edges = gvol::cone_edges(apex, c, 2);
    REQUIRE(edges.size() == 4);
    CHECK(norm(edges[1][0] - apex.origin) == doctest::Approx(1000.0));
    CHECK(norm(edges[2][0] - apex.origin) == doctest::Approx(1000.0));
    // A rectangle's and a sector's corners
    CHECK(gvol::cone_edges(apex, cone_shaped("rectangle"), 9).size() == 5);
    CHECK(gvol::cone_edges(apex, cone_shaped("sector"), 9).size() == 5);
    // A sector all round: the rims of its bottom and its top, no corners
    gvol::Cone round = cone_shaped("sector");
    round.azimuths = {10.0, 10.0};
    CHECK(gvol::cone_edges(apex, round, 4).size() == 2);
}

TEST_CASE("cones: the footprint, within range, beyond the minimum range, out to the horizon") {
    // Straight down from 10 km: a circle on the ground, h tan(half-angle) across
    const gvol::Frame down = gvol::local_frame(15.0, 68.0, 10000.0, 0.0, -90.0, 0.0);
    gvol::Cone c;
    c.half_angles = {30.0, 30.0};
    c.range = 1e6;
    auto rings = gvol::cone_footprint(down, c);
    REQUIRE(rings.size() == 1);
    double least = 0.0;
    double most = 0.0;
    std::tie(least, most) = reach(down, rings[0]);
    CHECK(least == doctest::Approx(10000.0 * std::tan(30.0 * DEG)).epsilon(1e-3));
    CHECK(most == doctest::Approx(10000.0 * std::tan(30.0 * DEG)).epsilon(1e-3));
    for (const Vec3& p : rings[0]) {
        CHECK(std::abs(gm::point_to_geodetic(p).height) < 1e-3);
    }
    // Shorter: the range's circle
    c.range = 10000.0 / std::cos(15.0 * DEG);
    rings = gvol::cone_footprint(down, c);
    REQUIRE(rings.size() == 1);
    std::tie(least, most) = reach(down, rings[0]);
    CHECK(least == doctest::Approx(10000.0 * std::tan(15.0 * DEG)).epsilon(1e-3));
    CHECK(most == doctest::Approx(10000.0 * std::tan(15.0 * DEG)).epsilon(1e-3));
    // A minimum range: a hole
    c.range = 1e6;
    c.min_range = 10000.0 / std::cos(10.0 * DEG);
    rings = gvol::cone_footprint(down, c);
    REQUIRE(rings.size() == 2);
    std::vector<double> sizes;
    for (const auto& ring : rings) {
        sizes.push_back(reach(down, ring).second);
    }
    std::sort(sizes.begin(), sizes.end());
    CHECK(sizes[0] == doctest::Approx(10000.0 * std::tan(10.0 * DEG)).epsilon(1e-3));
    CHECK(sizes[1] == doctest::Approx(10000.0 * std::tan(30.0 * DEG)).epsilon(1e-3));
    CHECK_FALSE(covered(down, rings, 0.0, 0.0));
    CHECK(covered(down, rings, 3000.0, 0.0));
    // None: short of the ground, pointing up, from under it; and the ground raised to the apex
    c.min_range = 0.0;
    c.range = 9000.0;
    CHECK(gvol::cone_footprint(down, c).empty());
    c.range = 1e6;
    CHECK(gvol::cone_footprint(gvol::local_frame(15.0, 68.0, 10000.0, 0.0, 90.0), c).empty());
    CHECK(gvol::cone_footprint(gvol::local_frame(15.0, 68.0, -5.0, 0.0, -90.0), c).empty());
    CHECK(gvol::cone_footprint(down, c, 10100.0).empty());
    // A raised ground: smaller
    rings = gvol::cone_footprint(down, c, 4000.0);
    REQUIRE(rings.size() == 1);
    CHECK(reach(down, rings[0]).second ==
          doctest::Approx(6000.0 * std::tan(30.0 * DEG)).epsilon(2e-3));

    // From a satellite, wider than the Earth: out to the horizon, about 2860 km away
    const gvol::Frame high = gvol::local_frame(15.0, 68.0, 700000.0, 0.0, -90.0, 0.0);
    c.half_angles = {89.0, 89.0};
    c.range = 1e7;
    rings = gvol::cone_footprint(high, c);
    REQUIRE(rings.size() == 1);
    std::tie(least, most) = reach(high, rings[0]);
    CHECK(least > 2800e3);
    CHECK(most < 2920e3);
    for (const Vec3& p : rings[0]) { // the line of sight grazes the Earth there
        const gm::Geodetic g = gm::point_to_geodetic(p);
        CHECK(std::abs(dot(gm::surface_normal(g.lon, g.lat), gm::normalize(p - high.origin))) <
              0.01);
    }

    // A radar's sector looking down from a hill: between the elevations' distances, within
    // its azimuths
    const gvol::Frame hill = gvol::local_frame(15.0, 68.0, 1000.0);
    gvol::Cone radar;
    radar.shape = "sector";
    radar.azimuths = {80.0, 100.0};
    radar.elevations = {-20.0, -5.0};
    radar.range = 20000.0;
    rings = gvol::cone_footprint(hill, radar);
    REQUIRE(rings.size() == 1);
    std::tie(least, most) = reach(hill, rings[0]);
    CHECK(least == doctest::Approx(1000.0 / std::tan(20.0 * DEG)).epsilon(0.01));
    CHECK(most > 11000.0); // 1000 / tan 5 = 11430, and farther as the Earth curves away
    CHECK(most < 11700.0);
    for (const Vec3& p : rings[0]) {
        const gm::Geodetic q = gm::point_to_geodetic(p);
        const double azimuth = gl::wgs84_inverse(15.0, 68.0, q.lon, q.lat).azimuth;
        CHECK(azimuth > 79.5);
        CHECK(azimuth < 100.5);
    }

    // Its edge through the zenith (elevation 40, half-angle 50): the part below the horizon,
    // each point in the cone and in range
    const gvol::Frame raised = gvol::local_frame(15.0, 68.0, 1000.0, 0.0, 40.0, 0.0);
    gvol::Cone wide;
    wide.half_angles = {50.0, 50.0};
    wide.range = 20000.0;
    rings = gvol::cone_footprint(raised, wide);
    REQUIRE_FALSE(rings.empty());
    for (const auto& ring : rings) {
        for (const Vec3& p : ring) {
            CHECK(std::acos(dot(gm::normalize(p - raised.origin), raised.front)) < 50.01 * DEG);
            CHECK(norm(p - raised.origin) < 20000.0 + 1e-3);
        }
    }
    CHECK(covered(raised, rings, 0.0, 1000.0 / std::tan(10.0 * DEG) + 200.0)); // its lowest ray
    CHECK_FALSE(covered(raised, rings, 0.0, 2000.0));                          // too steep
    CHECK_FALSE(covered(raised, rings, 0.0, 25000.0));                         // too far
    // Wider than half of all directions, up: what is in it round the hollow below the apex
    const gvol::Frame upwards = gvol::local_frame(15.0, 68.0, 1000.0, 0.0, 90.0, 0.0);
    wide.half_angles = {120.0, 120.0};
    wide.range = 10000.0;
    rings = gvol::cone_footprint(upwards, wide);
    REQUIRE(rings.size() == 2);
    sizes.clear();
    for (const auto& ring : rings) {
        sizes.push_back(reach(upwards, ring).second);
    }
    std::sort(sizes.begin(), sizes.end());
    CHECK(sizes[0] == doctest::Approx(1000.0 / std::tan(30.0 * DEG)).epsilon(2e-3));
    CHECK(sizes[1] ==
          doctest::Approx(std::sqrt(10000.0 * 10000.0 - 1000.0 * 1000.0)).epsilon(2e-3));
    CHECK(covered(upwards, rings, 0.0, 5000.0));
    CHECK_FALSE(covered(upwards, rings, 0.0, 1000.0));
}

TEST_CASE("cones as items: validated, their parts, their centre line, their outline on a map") {
    go::ConeItem beam;
    beam.lon = 15.0;
    beam.lat = 68.0;
    beam.alt = 5000.0;
    beam.half_angle = 1.0;
    beam.range = 20000.0;
    beam.target = go::GeoPoint{15.05, 68.05, 0.0};
    beam.footprint = true;

    SUBCASE("validated") {
        CHECK_NOTHROW(go::validate(beam));
        const auto refused = [&](auto change) {
            go::ConeItem bad = beam;
            change(bad);
            CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        };
        refused([](go::ConeItem& c) { c.shape = "square"; });
        refused([](go::ConeItem& c) { c.half_angle = 0.0; });
        refused([](go::ConeItem& c) { c.half_angle = 180.0; });
        refused([](go::ConeItem& c) {
            c.shape = "ellipse";
            c.half_angles = std::array<double, 2>{95.0, 10.0};
        });
        refused([](go::ConeItem& c) {
            c.shape = "sector";
            c.sector_elevations = {10.0, 5.0};
        });
        refused([](go::ConeItem& c) { c.range = 0.0; });
        refused([](go::ConeItem& c) { c.min_range = c.range; });
        refused([](go::ConeItem& c) { c.direction = std::array<double, 3>{1.0, 0.0, 0.0}; });
        refused([](go::ConeItem& c) {
            c.target.reset();
            c.direction = std::array<double, 3>{0.0, 0.0, 0.0};
        });
        refused([](go::ConeItem& c) { c.side_lines = -1; });
        refused([](go::ConeItem& c) { c.lat = 91.0; });
        refused([](go::ConeItem& c) { c.roll = std::nan(""); });
        refused([](go::ConeItem& c) { (*c.target)[1] = 95.0; });
        go::ConeItem ellipse = beam;
        ellipse.shape = "ellipse"; // half_angles left out: both half_angle
        CHECK_NOTHROW(go::validate(ellipse));
    }

    SUBCASE("its parts, and its footprint around the target") {
        CHECK(go::altitude_mode_of(beam) == "msl");
        CHECK(go::follows_ground(beam)); // the footprint, on the ground under the apex
        const std::vector<go::Part> parts = go::build_parts(beam, "beam");
        std::vector<std::string> roles;
        for (const go::Part& p : parts) {
            roles.push_back(p.set->set_id.second);
        }
        CHECK(roles ==
              std::vector<std::string>{"fill", "outline", "footprint fill", "footprint line"});
        const auto& fill = static_cast<const gmesh::MeshPart&>(*parts[0].set);
        CHECK(fill.closed);
        CHECK(fill.translucent);
        CHECK(static_cast<const gl::LineSet&>(*parts[1].set).path == "straight");
        // A narrow beam: its footprint's middle on the target
        const std::vector<go::Ring> rings = go::map_outline(beam);
        REQUIRE(rings.size() == 1);
        double lon = 0.0;
        double lat = 0.0;
        for (std::size_t i = 0; i + 1 < rings[0].size(); ++i) {
            lon += rings[0][i][0];
            lat += rings[0][i][1];
        }
        lon /= static_cast<double>(rings[0].size() - 1);
        lat /= static_cast<double>(rings[0].size() - 1);
        CHECK(gl::wgs84_inverse(15.05, 68.05, lon, lat).distance < 20.0);

        // The same line as a direction (ECEF), and as azimuth and elevation: the same
        // footprint
        const Vec3 apex = gm::geodetic_point(15.0, 68.0, 5000.0);
        const Vec3 along = gm::geodetic_point(15.05, 68.05, 0.0) - apex;
        go::ConeItem directed = beam;
        directed.target.reset();
        directed.direction = std::array<double, 3>{along.x, along.y, along.z};
        go::ConeItem turned = directed;
        turned.direction.reset();
        const gm::Enu enu = gm::enu_axes(15.0, 68.0);
        const Vec3 u = gm::normalize(along);
        turned.azimuth = std::atan2(dot(u, enu.east), dot(u, enu.north)) / DEG;
        turned.elevation = std::asin(dot(u, enu.up)) / DEG;
        for (const go::ConeItem* other : {&directed, &turned}) {
            const std::vector<go::Ring> same = go::map_outline(*other);
            REQUIRE(same.size() == 1);
            REQUIRE(same[0].size() == rings[0].size());
            for (std::size_t i = 0; i < same[0].size(); i += 17) {
                CHECK(same[0][i][0] == doctest::Approx(rings[0][i][0]).epsilon(1e-9));
                CHECK(same[0][i][1] == doctest::Approx(rings[0][i][1]).epsilon(1e-9));
            }
        }
    }

    SUBCASE("on a 2D map without a footprint: its outline seen from above") {
        go::ConeItem level; // looking north, level, from 1000 m
        level.lon = 15.0;
        level.lat = 68.0;
        level.alt = 1000.0;
        CHECK_FALSE(go::follows_ground(level));
        const std::vector<go::Ring> rings = go::map_outline(level);
        REQUIRE(rings.size() == 1);
        double north = 0.0;
        double east = 0.0;
        for (const go::GeoPoint& p : rings[0]) {
            const gl::GeodesicInverse d = gl::wgs84_inverse(15.0, 68.0, p[0], p[1]);
            north = std::max(north, d.distance * std::cos(d.azimuth * DEG));
            east = std::max(east, d.distance * std::sin(d.azimuth * DEG));
        }
        CHECK(north == doctest::Approx(10000.0).epsilon(1e-3));
        CHECK(east == doctest::Approx(10000.0 * std::sin(10.0 * DEG)).epsilon(1e-3));
        // With a footprint: that, from where its lowest ray meets the ground
        level.footprint = true;
        const std::vector<go::Ring> foot = go::map_outline(level);
        REQUIRE(foot.size() == 1);
        double nearest = 1e30;
        for (const go::GeoPoint& p : foot[0]) {
            nearest = std::min(nearest, gl::wgs84_inverse(15.0, 68.0, p[0], p[1]).distance);
        }
        CHECK(nearest == doctest::Approx(1000.0 / std::tan(10.0 * DEG)).epsilon(1e-2));
        // A footprint asked for that the cone does not reach: the outline from above
        level.elevation = 20.0;
        CHECK(go::map_outline(level).size() == 1);
    }

    SUBCASE("on the ground, and exaggerated: the apex and the target raised, the cone kept") {
        go::ConeItem radar;
        radar.shape = "sector";
        CHECK(go::altitude_mode_of(radar) == "ground");
        CHECK(go::follows_ground(radar));
        const go::Item raised = go::scaled(beam, 2.0);
        const auto& cone = std::get<go::ConeItem>(raised);
        CHECK(cone.alt == 10000.0);
        CHECK((*cone.target)[2] == 0.0);
        CHECK(cone.range == 20000.0);
        go::ConeItem aimed_high = beam;
        (*aimed_high.target)[2] = 300.0;
        CHECK((*std::get<go::ConeItem>(go::scaled(aimed_high, 2.0)).target)[2] == 600.0);
    }
}
