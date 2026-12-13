// GlobeOutlines: the ready-made
// outlines (circle, ellipse, sector, annulus) and corridors, and corridors as shapes
// (globe_objects). Areas are measured in the azimuthal equidistant plane round
// each shape, which over these few kilometres is a plane to well within the tolerances.

#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_outlines.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace gl = mapglobe::globe_lines;
namespace gmesh = mapglobe::globe_meshes;
namespace go = mapglobe::globe_objects;
namespace gout = mapglobe::globe_outlines;

constexpr double PI = std::numbers::pi;
constexpr double DEG = PI / 180.0;

using XY = std::array<double, 2>;

/// East and north metres from (lon0, lat0): distance and azimuth kept.
XY metres(const gout::GeoPoint& p, double lon0, double lat0) {
    const gl::GeodesicInverse g = gl::wgs84_inverse(lon0, lat0, p[0], p[1]);
    return {g.distance * std::sin(g.azimuth * DEG), g.distance * std::cos(g.azimuth * DEG)};
}

std::vector<XY> metres(const gout::Ring& ring, double lon0, double lat0) {
    std::vector<XY> out;
    for (const gout::GeoPoint& p : ring) {
        out.push_back(metres(p, lon0, lat0));
    }
    return out;
}

/// The area inside a closed ring (its first point again at its end).
double area(const std::vector<XY>& xy) {
    double twice = 0.0;
    for (std::size_t i = 0; i + 1 < xy.size(); ++i) {
        twice += xy[i][0] * xy[i + 1][1] - xy[i + 1][0] * xy[i][1];
    }
    return 0.5 * std::abs(twice);
}

double area(const std::vector<gout::Ring>& rings, double lon0, double lat0) {
    // Even-odd: the outer ring less its holes (the rings here nest at most once)
    std::vector<double> areas;
    for (const gout::Ring& r : rings) {
        areas.push_back(area(metres(r, lon0, lat0)));
    }
    std::sort(areas.rbegin(), areas.rend());
    double total = 0.0;
    for (std::size_t i = 0; i < areas.size(); ++i) {
        total += i == 0 ? areas[i] : -areas[i];
    }
    return total;
}

double cross(const XY& o, const XY& a, const XY& b) {
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
}

/// No two edges of the closed ring cross (edges that share a point may touch there).
bool simple(const std::vector<XY>& xy) {
    const std::size_t n = xy.size() - 1;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 2; j < n; ++j) {
            if (i == 0 && j == n - 1) {
                continue;
            }
            const XY& a = xy[i];
            const XY& b = xy[i + 1];
            const XY& c = xy[j];
            const XY& d = xy[j + 1];
            const double d1 = cross(a, b, c);
            const double d2 = cross(a, b, d);
            const double d3 = cross(c, d, a);
            const double d4 = cross(c, d, b);
            if (((d1 > 0.0 && d2 < 0.0) || (d1 < 0.0 && d2 > 0.0)) &&
                ((d3 > 0.0 && d4 < 0.0) || (d3 < 0.0 && d4 > 0.0))) {
                return false;
            }
        }
    }
    return true;
}

bool inside(const std::vector<XY>& ring, const XY& p) {
    bool in = false;
    for (std::size_t i = 0, j = ring.size() - 2; i + 1 < ring.size(); j = i++) {
        if ((ring[i][1] > p[1]) != (ring[j][1] > p[1]) &&
            p[0] < (ring[j][0] - ring[i][0]) * (p[1] - ring[i][1]) / (ring[j][1] - ring[i][1]) +
                       ring[i][0]) {
            in = !in;
        }
    }
    return in;
}

gout::GeoPoint step(const gout::GeoPoint& p, double azimuth, double distance, double alt = 0.0) {
    const gl::LonLat q = gl::wgs84_forward(p[0], p[1], azimuth, distance);
    return {q.lon, q.lat, alt};
}

double distance(const gout::GeoPoint& a, const gout::GeoPoint& b) {
    return gl::wgs84_inverse(a[0], a[1], b[0], b[1]).distance;
}

} // namespace

TEST_CASE("outlines: a circle, an ellipse, a sector and a ring with a hole") {
    const double lon = 10.75;
    const double lat = 59.91;

    SUBCASE("circle: every point the radius from the centre, closed") {
        const gout::Ring ring = gout::circle(lon, lat, 25000.0, 300.0);
        CHECK(ring.size() == 181);
        CHECK(ring.front() == ring.back());
        for (const gout::GeoPoint& p : ring) {
            CHECK(distance({lon, lat, 0.0}, p) == doctest::Approx(25000.0).epsilon(1e-9));
            CHECK(p[2] == 300.0);
        }
        CHECK(metres(ring[0], lon, lat)[1] == doctest::Approx(25000.0));  // north first
        CHECK(metres(ring[45], lon, lat)[0] == doctest::Approx(25000.0)); // east at 90
        CHECK(area(metres(ring, lon, lat)) ==
              doctest::Approx(PI * 25000.0 * 25000.0).epsilon(3e-4)); // 180 chords
        CHECK(gout::circle(lon, lat, 1000.0, 0.0, 90.0).size() == gout::MIN_POINTS + 1);
        CHECK_THROWS_AS(gout::circle(lon, lat, 0.0), std::invalid_argument);
        CHECK_THROWS_AS(gout::circle(lon, 91.0, 10.0), std::invalid_argument);
        CHECK_THROWS_AS(gout::circle(lon, lat, 10.0, 0.0, 0.0), std::invalid_argument);
    }

    SUBCASE("ellipse: its axes along the azimuth and square to it") {
        const gout::Ring ring = gout::ellipse(lon, lat, 10000.0, 4000.0, 30.0);
        CHECK(ring.size() == 181);
        const XY major = metres(ring[0], lon, lat);
        CHECK(std::hypot(major[0], major[1]) == doctest::Approx(10000.0));
        CHECK(std::atan2(major[0], major[1]) / DEG == doctest::Approx(30.0));
        const XY minor = metres(ring[45], lon, lat);
        CHECK(std::hypot(minor[0], minor[1]) == doctest::Approx(4000.0));
        CHECK(std::atan2(minor[0], minor[1]) / DEG == doctest::Approx(120.0));
        CHECK(area(metres(ring, lon, lat)) == doctest::Approx(PI * 10000.0 * 4000.0).epsilon(3e-4));
    }

    SUBCASE("sector: a pie clockwise from one azimuth to the other") {
        const gout::Ring pie = gout::sector(lon, lat, 5000.0, 30.0, 120.0, 0.0, 50.0);
        CHECK(pie.front() == pie.back());
        CHECK(pie.front() == gout::GeoPoint{lon, lat, 50.0});
        CHECK(pie.size() == 1 + 46 + 1); // the centre, 45 pieces of 2 degrees, closed
        const XY first = metres(pie[1], lon, lat);
        CHECK(std::atan2(first[0], first[1]) / DEG == doctest::Approx(30.0));
        const XY last = metres(pie[pie.size() - 2], lon, lat);
        CHECK(std::atan2(last[0], last[1]) / DEG == doctest::Approx(120.0));
        CHECK(area(metres(pie, lon, lat)) ==
              doctest::Approx(PI * 5000.0 * 5000.0 / 4.0).epsilon(3e-4));
        // Round past north: from 350 to 10 is 20 degrees
        const gout::Ring north = gout::sector(lon, lat, 5000.0, 350.0, 10.0);
        CHECK(area(metres(north, lon, lat)) ==
              doctest::Approx(PI * 5000.0 * 5000.0 / 18.0).epsilon(3e-4));
        // With an inner radius: between the two
        const gout::Ring part = gout::sector(lon, lat, 5000.0, 30.0, 120.0, 2000.0);
        CHECK(part.size() == 2 * 46 + 1);
        CHECK(area(metres(part, lon, lat)) ==
              doctest::Approx(PI * (5000.0 * 5000.0 - 2000.0 * 2000.0) / 4.0).epsilon(3e-4));
        // Equal azimuths: the whole circle
        CHECK(gout::sector(lon, lat, 5000.0, 40.0, 40.0) == gout::circle(lon, lat, 5000.0));
        CHECK_THROWS_AS(gout::sector(lon, lat, 5000.0, 40.0, 40.0, 100.0), std::invalid_argument);
        CHECK_THROWS_AS(gout::sector(lon, lat, 5000.0, 0.0, 90.0, 5000.0), std::invalid_argument);
    }

    SUBCASE("annulus: the outer circle and the hole") {
        const std::vector<gout::Ring> rings = gout::annulus(lon, lat, 8000.0, 3000.0, 10.0);
        REQUIRE(rings.size() == 2);
        CHECK(distance({lon, lat, 0.0}, rings[0][7]) == doctest::Approx(8000.0));
        CHECK(distance({lon, lat, 0.0}, rings[1][7]) == doctest::Approx(3000.0));
        CHECK(area(rings, lon, lat) ==
              doctest::Approx(PI * (8000.0 * 8000.0 - 3000.0 * 3000.0)).epsilon(3e-4));
        CHECK_THROWS_AS(gout::annulus(lon, lat, 3000.0, 3000.0), std::invalid_argument);
    }
}

TEST_CASE("corridors: a band along a path, joined round, mitred or bevelled at corners") {
    const gout::GeoPoint start = {13.6, 66.9, 0.0};

    SUBCASE("straight: the sides half the width out, square across the ends") {
        const gout::GeoPoint end = step(start, 40.0, 20000.0);
        const gout::Ring path = {start, end};
        const std::vector<gout::Ring> rings = gout::corridor({&path, 1}, 3000.0);
        REQUIRE(rings.size() == 1);
        const gout::GeoPoint mid = step(start, 40.0, 10000.0);
        const std::vector<XY> xy = metres(rings[0], mid[0], mid[1]);
        CHECK(area(xy) == doctest::Approx(3000.0 * 20000.0).epsilon(1e-5));
        CHECK(simple(xy));
        // Every point is 1500 m from the centre line, or on it at the ends
        const XY a = metres(start, mid[0], mid[1]);
        const XY b = metres(end, mid[0], mid[1]);
        const double length = std::hypot(b[0] - a[0], b[1] - a[1]);
        for (const XY& p : xy) {
            const double off = std::abs(cross(a, b, p)) / length;
            CHECK((std::abs(off - 1500.0) < 0.1 || off < 0.1));
        }
    }

    SUBCASE("a right-angle turn, with each kind of corner") {
        const gout::GeoPoint corner = step(start, 0.0, 10000.0);
        const gout::GeoPoint end = step(corner, 90.0, 10000.0);
        const gout::Ring path = {start, corner, end};
        const double w = 2000.0;
        const double base = w * 20000.0 - w * w / 4.0; // the two arms, less where they overlap
        const double round =
            gout::corridor({&path, 1}, w, "round").size() == 1
                ? area(gout::corridor({&path, 1}, w, "round"), corner[0], corner[1])
                : 0.0;
        const double mitre = area(gout::corridor({&path, 1}, w, "mitre"), corner[0], corner[1]);
        const double bevel = area(gout::corridor({&path, 1}, w, "bevel"), corner[0], corner[1]);
        // Outside the corner: a quarter disc, a square, a triangle (the round one in 10-degree
        // chords)
        CHECK(round == doctest::Approx(base + PI * w * w / 16.0 * 0.99493).epsilon(2e-5));
        CHECK(mitre == doctest::Approx(base + w * w / 4.0).epsilon(2e-5));
        CHECK(bevel == doctest::Approx(base + w * w / 8.0).epsilon(2e-5));
        // The mitre's point is half the width times the square root of 2 out
        const std::vector<gout::Ring> mitred = gout::corridor({&path, 1}, w, "mitre");
        double farthest = 0.0; // of the points near the corner
        for (const gout::GeoPoint& p : mitred[0]) {
            const double d = distance(corner, p);
            farthest = std::max(farthest, d < 3000.0 ? d : 0.0);
        }
        CHECK(farthest == doctest::Approx(1000.0 * std::sqrt(2.0)).epsilon(1e-5)); // mm
        // A hairpin is sharper than the mitre limit: bevelled, so nothing reaches past the
        // arms' ends (a mitre would reach 23 half-widths out)
        const gout::Ring hairpin = {start, corner, step(corner, 175.0, 10000.0)};
        double reach = 0.0;
        const auto bevelled = gout::corridor({&hairpin, 1}, w, "mitre");
        for (const gout::GeoPoint& p : bevelled[0]) {
            reach = std::max(reach, distance(corner, p));
        }
        CHECK(reach < 10000.0 + 1.5 * 1000.0);
    }

    SUBCASE("tight turns, a path that crosses itself, and two that cross: no holes, no loops") {
        // A wiggling track: 100 m steps, a 2 km wide corridor
        gout::Ring track = {start};
        for (int i = 0; i < 300; ++i) {
            track.push_back(step(track.back(), 45.0 + 35.0 * std::sin(i * 0.4), 100.0));
        }
        const std::vector<gout::Ring> rings = gout::corridor({&track, 1}, 2000.0);
        REQUIRE(rings.size() == 1);
        const std::vector<XY> xy = metres(rings[0], track[150][0], track[150][1]);
        CHECK(simple(xy));
        for (std::size_t i = 1; i + 1 < track.size(); ++i) { // the ends are on the edge
            CHECK(inside(xy, metres(track[i], track[150][0], track[150][1])));
        }
        // Two paths crossing at right angles: one ring, the crossing counted once
        const gout::GeoPoint centre = step(start, 0.0, 5000.0);
        const gout::Ring one = {step(centre, 0.0, 5000.0), step(centre, 180.0, 5000.0)};
        const gout::Ring two = {step(centre, 90.0, 5000.0), step(centre, 270.0, 5000.0)};
        const gout::Ring both[2] = {one, two};
        const std::vector<gout::Ring> cross_rings = gout::corridor(both, 1000.0);
        REQUIRE(cross_rings.size() == 1);
        CHECK(area(cross_rings, centre[0], centre[1]) ==
              doctest::Approx(2.0 * 1000.0 * 10000.0 - 1000.0 * 1000.0).epsilon(2e-5));
        // A loop round a square: the band has a hole in the middle
        const gout::GeoPoint b = step(start, 0.0, 10000.0);
        const gout::GeoPoint c = step(b, 90.0, 10000.0);
        const gout::GeoPoint d = step(c, 180.0, 10000.0);
        const gout::Ring loop = {start, b, c, d, start};
        const std::vector<gout::Ring> square = gout::corridor({&loop, 1}, 1000.0, "mitre");
        CHECK(square.size() == 2);
    }

    SUBCASE("heights along the path, and across 180 degrees") {
        const gout::GeoPoint top = step(start, 90.0, 20000.0, 1000.0);
        const gout::Ring climb = {start, top};
        const std::vector<gout::Ring> rings = gout::corridor({&climb, 1}, 2000.0);
        REQUIRE(rings.size() == 1);
        for (const gout::GeoPoint& p : rings[0]) {
            CHECK(p[2] >= 0.0);
            CHECK(p[2] <= 1000.0);
            // Rising along the path: as far along as the point is
            const XY q = metres(p, start[0], start[1]);
            CHECK(p[2] == doctest::Approx(std::clamp(q[0] / 20.0, 0.0, 1000.0)).epsilon(0.01));
        }
        const gout::Ring date_line = {{179.95, -16.0, 0.0}, {-179.95, -16.0, 0.0}};
        const std::vector<gout::Ring> across = gout::corridor({&date_line, 1}, 500.0);
        REQUIRE(across.size() == 1);
        CHECK(area(across, 180.0, -16.0) ==
              doctest::Approx(500.0 * distance(date_line[0], date_line[1])).epsilon(1e-4));
    }

    SUBCASE("refused") {
        const gout::Ring path = {start, step(start, 0.0, 1000.0)};
        CHECK_THROWS_AS(gout::corridor({&path, 1}, 0.0), std::invalid_argument);
        CHECK_THROWS_AS(gout::corridor({&path, 1}, 10.0, "square"), std::invalid_argument);
        CHECK_THROWS_AS(gout::corridor({&path, 1}, 10.0, "round", "straight"),
                        std::invalid_argument);
        const gout::Ring one_point = {start, start};
        CHECK(gout::corridor({&one_point, 1}, 10.0).empty());
        const gout::Ring far = {{0.0, 0.0, 0.0}, {90.0, 0.0, 0.0}, {179.0, 0.0, 0.0}};
        CHECK_THROWS_AS(gout::corridor({&far, 1}, 10.0), std::invalid_argument);
    }
}

TEST_CASE("corridors as shapes: drawn as the closed shape of their bands") {
    go::ShapeItem corridor;
    corridor.rings = {{{13.6, 66.9, 0.0}, {13.8, 67.0, 0.0}, {14.0, 66.95, 0.0}}};
    corridor.corridor_width = 3000.0;
    corridor.fill_colour = "#8000a0ff";

    SUBCASE("validated") {
        CHECK_NOTHROW(go::validate(corridor));
        go::ShapeItem closed = corridor;
        closed.closed = true;
        CHECK_THROWS_AS(go::validate(closed), std::invalid_argument);
        go::ShapeItem straight = corridor;
        straight.interpolation = "straight";
        CHECK_THROWS_AS(go::validate(straight), std::invalid_argument);
        go::ShapeItem corners = corridor;
        corners.corners = "square";
        CHECK_THROWS_AS(go::validate(corners), std::invalid_argument);
        go::ShapeItem negative = corridor;
        negative.corridor_width = -1.0;
        CHECK_THROWS_AS(go::validate(negative), std::invalid_argument);
        // A corridor may be a prism; a plain line may not
        go::ShapeItem prism = corridor;
        prism.top_altitude = 2000.0;
        CHECK_NOTHROW(go::validate(prism));
        go::ShapeItem line = prism;
        line.corridor_width = 0.0;
        CHECK_THROWS_AS(go::validate(line), std::invalid_argument);
    }

    SUBCASE("the same parts as the band given as a closed shape") {
        corridor.top_altitude = 2000.0;
        corridor.extrude = true;
        const go::ShapeItem band = go::as_drawn(corridor);
        CHECK(band.closed);
        CHECK(band.corridor_width == 0.0);
        CHECK(band.rings == gout::corridor(corridor.rings, 3000.0));
        const std::vector<go::Part> parts = go::build_parts(corridor, "c");
        const std::vector<go::Part> same = go::build_parts(band, "c");
        REQUIRE(parts.size() == same.size());
        std::vector<std::string> roles;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            roles.push_back(parts[i].set->set_id.second);
            CHECK(parts[i].set->set_id == same[i].set->set_id);
            if (parts[i].kind == go::PartKind::meshes) {
                CHECK(static_cast<const gmesh::MeshPart&>(*parts[i].set).triangle_count ==
                      static_cast<const gmesh::MeshPart&>(*same[i].set).triangle_count);
            }
        }
        CHECK(roles ==
              std::vector<std::string>{"fill", "top", "walls", "line", "top line", "wall"});
        // Any other shape is drawn as it is
        go::ShapeItem plain;
        plain.rings = corridor.rings;
        CHECK(go::as_drawn(plain).rings == plain.rings);
    }
}
