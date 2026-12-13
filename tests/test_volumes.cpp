// GlobeVolumes and the SphereItem: the
// turned local frame, the ellipsoid's surface, rings and outline seen from above, the
// sphere's parts, and a volume seen through drawn far side first. The pictures
// are made with mapglobe_snapshot --shapes.

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_volumes.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace gd = mapglobe::globe_device;
namespace gl = mapglobe::globe_lines;
namespace gm = mapglobe::globe_math;
namespace gmesh = mapglobe::globe_meshes;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gvol = mapglobe::globe_volumes;
using mapglobe::Vec3;

constexpr double DEG = std::numbers::pi / 180.0;

void check_close(Vec3 a, Vec3 b, double tolerance = 1e-12) {
    CHECK(norm(a - b) < tolerance);
}

/// How far a point is out on the ellipsoid of these radii in the frame: 1 on it.
double level(const gvol::Frame& f, const std::array<double, 3>& radii, Vec3 p) {
    const Vec3 d = p - f.origin;
    const double x = dot(d, f.right) / radii[0];
    const double y = dot(d, f.front) / radii[1];
    const double z = dot(d, f.up) / radii[2];
    return x * x + y * y + z * z;
}

class StillHost : public gd::Host {
public:
    double wall_time() override { return 1.7e9; }
    void request_redraw() override {}
};

struct SideDraw {
    int pipeline = 0;
    int vertex_buffer = 0;
    double side = 0.0;
};

/// The mesh draws of a frame's screen pass, in order, with the side each one keeps.
std::vector<SideDraw> mesh_draws(const gd::Frame& frame) {
    std::vector<SideDraw> out;
    for (const gd::DepthSlice& slice : frame.passes.back().slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            const gd::DrawCommand& d = slice.draws[i];
            if (d.pipeline == gd::PIPELINE_MESH || d.pipeline == gd::PIPELINE_MESH_TRANSLUCENT) {
                out.push_back({d.pipeline, d.vertex_buffer,
                               slice.draw_uniforms[i * gd::DRAW_UNIFORM_FLOATS + 37]});
            }
        }
    }
    return out;
}

} // namespace

TEST_CASE("volumes: a frame turned by heading, pitch and roll") {
    // Not turned: right, front and up are east, north and up
    gvol::Axes a = gvol::turned(0.0, 0.0, 0.0);
    check_close(a.right, {1.0, 0.0, 0.0});
    check_close(a.front, {0.0, 1.0, 0.0});
    check_close(a.up, {0.0, 0.0, 1.0});
    // Heading 90: the front east, the right side south
    a = gvol::turned(90.0, 0.0, 0.0);
    check_close(a.front, {1.0, 0.0, 0.0});
    check_close(a.right, {0.0, -1.0, 0.0});
    // Pitch 90: the front up, the top facing back (south)
    a = gvol::turned(0.0, 90.0, 0.0);
    check_close(a.front, {0.0, 0.0, 1.0});
    check_close(a.up, {0.0, -1.0, 0.0});
    // Roll 90: the right side down
    a = gvol::turned(0.0, 0.0, 90.0);
    check_close(a.right, {0.0, 0.0, -1.0});
    check_close(a.up, {1.0, 0.0, 0.0});
    // Each turn about the axes as already turned: heading 90 then pitch 30 raises the front
    // (now east) by 30 degrees
    a = gvol::turned(90.0, 30.0, 10.0);
    check_close(a.front, {std::cos(30.0 * DEG), 0.0, std::sin(30.0 * DEG)});
    CHECK(std::abs(dot(a.right, a.front)) < 1e-15);
    CHECK(std::abs(dot(a.right, a.up)) < 1e-15);
    CHECK(norm(a.up) == doctest::Approx(1.0));
    check_close(cross(a.right, a.front), a.up); // right-handed, as east, north, up

    // At a place: the origin on the ellipsoid's normal there, the axes in ECEF
    const gvol::Frame f = gvol::local_frame(10.0, 60.0, 500.0, 90.0);
    check_close(f.origin, gm::geodetic_point(10.0, 60.0, 500.0), 1e-6);
    const gm::Enu enu = gm::enu_axes(10.0, 60.0);
    check_close(f.front, enu.east);
    check_close(f.up, enu.up);
    check_close(f.at(1.0, 2.0, 3.0), f.origin + f.direction(1.0, 2.0, 3.0));
}

TEST_CASE("volumes: an ellipsoid's surface, rings, and its outline seen from above") {
    const std::array<double, 3> radii = {3000.0, 1500.0, 800.0};
    const gvol::Frame f = gvol::local_frame(15.0, 68.0, 2000.0, 30.0, 20.0, -10.0);

    const gvol::Surface s = gvol::ellipsoid_surface(f, radii);
    CHECK(s.points.size() == static_cast<std::size_t>((gvol::SLICES + 1) * (gvol::STACKS + 1)));
    CHECK(s.normals.size() == s.points.size());
    CHECK(s.triangles.size() == static_cast<std::size_t>(2 * gvol::SLICES * (gvol::STACKS - 1)));
    for (std::size_t i = 0; i < s.points.size(); i += 7) {
        CHECK(level(f, radii, s.points[i]) == doctest::Approx(1.0).epsilon(1e-9));
        CHECK(norm(s.normals[i]) == doctest::Approx(1.0));
        CHECK(dot(s.normals[i], s.points[i] - f.origin) > 0.0); // out
    }
    for (const auto& t : s.triangles) { // none without an area
        const Vec3 n = cross(s.points[t[1]] - s.points[t[0]], s.points[t[2]] - s.points[t[0]]);
        CHECK(norm(n) > 0.0);
    }

    const auto rings = gvol::ellipsoid_rings(f, radii, 3, 2);
    REQUIRE(rings.size() == 5);
    for (const auto& ring : rings) {
        CHECK(ring.size() == gvol::RING_POINTS + 1);
        CHECK(ring.front().x == ring.back().x);
        for (const Vec3& p : ring) {
            CHECK(level(f, radii, p) == doctest::Approx(1.0).epsilon(1e-9));
        }
    }
    // One ring round the middle: through the right and front ends
    const auto middle = gvol::ellipsoid_rings(f, radii, 1, 0);
    check_close(middle[0][0], f.at(0.0, 1500.0, 0.0), 1e-6);
    check_close(middle[0][gvol::RING_POINTS / 4], f.at(3000.0, 0.0, 0.0), 1e-6);

    // Seen from above: a sphere is a circle; an ellipsoid turned only by heading shows its
    // right and front radii, the right one along heading + 90
    gvol::FlatEllipse e = gvol::seen_from_above({500.0, 500.0, 500.0}, 10.0, 20.0, 30.0);
    CHECK(e.semi_major == doctest::Approx(500.0));
    CHECK(e.semi_minor == doctest::Approx(500.0));
    e = gvol::seen_from_above(radii, 30.0, 0.0, 0.0);
    CHECK(e.semi_major == doctest::Approx(3000.0));
    CHECK(e.semi_minor == doctest::Approx(1500.0));
    CHECK(e.azimuth == doctest::Approx(120.0));
    // Turned every way: the outline is as wide as the surface's points reach, along its
    // axes
    e = gvol::seen_from_above(radii, 30.0, 20.0, -10.0);
    const gvol::Frame flat = gvol::local_frame(0.0, 0.0, 0.0, 30.0, 20.0, -10.0);
    const gm::Enu at = gm::enu_axes(0.0, 0.0);
    const Vec3 major = at.east * std::sin(e.azimuth * DEG) + at.north * std::cos(e.azimuth * DEG);
    const Vec3 minor = at.east * std::cos(e.azimuth * DEG) - at.north * std::sin(e.azimuth * DEG);
    double reach_major = 0.0;
    double reach_minor = 0.0;
    for (const Vec3& p : gvol::ellipsoid_surface(flat, radii, 720, 360).points) {
        reach_major = std::max(reach_major, dot(p - flat.origin, major));
        reach_minor = std::max(reach_minor, dot(p - flat.origin, minor));
    }
    CHECK(reach_major == doctest::Approx(e.semi_major).epsilon(1e-4));
    CHECK(reach_minor == doctest::Approx(e.semi_minor).epsilon(1e-4));
    CHECK(e.semi_major < 3000.0);
    CHECK(e.semi_minor > 800.0);
}

TEST_CASE("spheres: validated, their parts, and their outline on a 2D map") {
    go::SphereItem dome;
    dome.lon = 15.0;
    dome.lat = 68.0;
    dome.radius = 10000.0;
    dome.rings = 3;
    dome.meridians = 4;

    SUBCASE("validated") {
        CHECK_NOTHROW(go::validate(dome));
        go::SphereItem bad = dome;
        bad.radius = 0.0;
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        bad = dome;
        bad.radii = std::array<double, 3>{100.0, -1.0, 100.0};
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        bad = dome;
        bad.lat = 95.0;
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        bad = dome;
        bad.rings = gvol::MAX_RINGS + 1;
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
        bad = dome;
        bad.heading = std::nan("");
        CHECK_THROWS_AS(go::validate(bad), std::invalid_argument);
    }

    SUBCASE("a closed mesh and its outline rings, on the ground without terrain") {
        CHECK(go::altitude_mode_of(dome) == "ground");
        CHECK(go::follows_ground(dome));
        const std::vector<go::Part> parts = go::build_parts(dome, "dome");
        REQUIRE(parts.size() == 2);
        CHECK(parts[0].set->set_id.second == "fill");
        const auto& fill = static_cast<const gmesh::MeshPart&>(*parts[0].set);
        CHECK(fill.closed);
        CHECK(fill.translucent); // "#602060ff": alpha 0x60
        CHECK(fill.lit);
        CHECK(fill.triangle_count ==
              static_cast<std::size_t>(2 * gvol::SLICES * (gvol::STACKS - 1)));
        CHECK(fill.low == doctest::Approx(-10000.0).epsilon(1e-3)); // half under the ground
        CHECK(fill.high == doctest::Approx(10000.0).epsilon(1e-3));
        CHECK(parts[1].set->set_id.second == "outline");
        const auto& outline = static_cast<const gl::LineSet&>(*parts[1].set);
        CHECK(outline.path == "straight");
        CHECK(outline.point_starts.size() == 7);
        // At an altitude above the sea (no terrain: the ellipsoid)
        go::SphereItem balloon = dome;
        balloon.radius = 50.0;
        balloon.alt = 3000.0;
        balloon.fill_colour = "#ffffffff";
        balloon.colour = "";
        CHECK(go::altitude_mode_of(balloon) == "msl");
        const std::vector<go::Part> opaque = go::build_parts(balloon, "balloon");
        REQUIRE(opaque.size() == 1);
        const auto& ball = static_cast<const gmesh::MeshPart&>(*opaque[0].set);
        CHECK_FALSE(ball.translucent);
        CHECK(ball.low == doctest::Approx(2950.0).epsilon(1e-6));
        CHECK(ball.high == doctest::Approx(3050.0).epsilon(1e-6));
        // Exaggerated: the centre is raised, the size kept
        const go::Item raised = go::scaled(balloon, 2.0);
        CHECK(std::get<go::SphereItem>(raised).alt == 6000.0);
        CHECK(std::get<go::SphereItem>(raised).radius == 50.0);
    }

    SUBCASE("on a 2D map: a circle, or the ellipse seen from above") {
        std::vector<go::Ring> rings = go::map_outline(dome);
        REQUIRE(rings.size() == 1);
        CHECK(gl::wgs84_inverse(15.0, 68.0, rings[0][10][0], rings[0][10][1]).distance ==
              doctest::Approx(10000.0));
        go::SphereItem ellipsoid = dome;
        ellipsoid.radii = std::array<double, 3>{3000.0, 1500.0, 800.0};
        ellipsoid.heading = 30.0;
        rings = go::map_outline(ellipsoid);
        REQUIRE(rings.size() == 1);
        // The first point is the end of the longer axis, at heading + 90
        const gl::GeodesicInverse first =
            gl::wgs84_inverse(15.0, 68.0, rings[0][0][0], rings[0][0][1]);
        CHECK(first.distance == doctest::Approx(3000.0));
        CHECK(first.azimuth == doctest::Approx(120.0));
        CHECK(go::map_outline(go::MeshItem{}).empty());
    }
}

TEST_CASE("spheres in a frame: seen through, the far side drawn before the near side") {
    StillHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    scene.camera.lon = 15.0;
    scene.camera.lat = 67.9;
    scene.camera.height = 3000.0;
    scene.camera.tilt = 80.0;
    gd::RecordingDevice device;

    const gm::Geodetic ahead =
        gm::point_to_geodetic(scene.camera.eye() + scene.camera.axes().forward * 10000.0);
    go::SphereItem seen_through;
    seen_through.lon = ahead.lon;
    seen_through.lat = ahead.lat;
    seen_through.alt = ahead.height;
    seen_through.altitude_mode = "ellipsoid";
    seen_through.radius = 2000.0;
    seen_through.colour = "";
    scene.add_object(seen_through, "seen through");
    std::vector<SideDraw> draws = mesh_draws(scene.render(device));
    REQUIRE(draws.size() == 2);
    CHECK(draws[0].pipeline == gd::PIPELINE_MESH_TRANSLUCENT);
    CHECK(draws[0].side == gmesh::SIDE_FAR);
    CHECK(draws[1].pipeline == gd::PIPELINE_MESH_TRANSLUCENT);
    CHECK(draws[1].side == gmesh::SIDE_NEAR);
    CHECK(draws[0].vertex_buffer == draws[1].vertex_buffer);

    // Opaque: one draw of both sides, as any mesh
    go::SphereItem solid = seen_through;
    solid.fill_colour = "#ff808080";
    scene.add_object(solid, "seen through");
    draws = mesh_draws(scene.render(device));
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].pipeline == gd::PIPELINE_MESH);
    CHECK(draws[0].side == 0.0);
}
