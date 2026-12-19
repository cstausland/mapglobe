// The demo's satellite camera (tools/demo_sensor.hpp): its orbit and its camera's angles;
// the camera's frame, its cone and a scene's camera placed with its pose all see the same
// ground; played as the demo plays it (poses and the ground seen given anew at each tick),
// everything is where it would be built at that time; the ground seen only grows.

#include "../tools/demo_sensor.hpp"

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_volumes.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numbers>
#include <string>

namespace {

namespace demo = mapglobe::demo;
namespace gd = mapglobe::globe_device;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gvol = mapglobe::globe_volumes;
using mapglobe::Vec3;

constexpr double D = std::numbers::pi / 180.0;

double angle_between(Vec3 a, Vec3 b) {
    return std::atan2(norm(cross(a, b)), dot(a, b)) / D;
}

/// The nearest of the points to p (metres).
double nearest(const std::vector<Vec3>& points, Vec3 p) {
    double best = 1e300;
    for (const Vec3& q : points) {
        best = std::min(best, norm(q - p));
    }
    return best;
}

void set_up(gs::GlobeScene& scene) {
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gs::ViewState view;
    view.lon = demo::SENSOR_VIEW[0];
    view.lat = demo::SENSOR_VIEW[1];
    view.height = demo::SENSOR_VIEW[2];
    view.heading = demo::SENSOR_VIEW[3];
    view.tilt = demo::SENSOR_VIEW[4];
    scene.apply_view_state(view);
    for (const auto& [object_id, item] : demo::sensor_objects("", 0.0)) {
        scene.add_object(item, object_id);
    }
}

void play(gs::GlobeScene& scene, double t) {
    const demo::SensorState state = demo::sensor_state(t);
    scene.set_object_poses(state.ids, state.poses);
    scene.set_grid_values("seen", state.seen);
}

bool same_levels(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t k = 0; k < a.size(); ++k) {
        if (!(a[k] == b[k] || (std::isnan(a[k]) && std::isnan(b[k])))) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("demo sensor: the orbit, and where the camera looks") {
    // Over Andøya in the middle of the pass, going south south-west, 700 km up
    const demo::Satellite middle = demo::satellite_at(0.5 * demo::PASS_SECONDS);
    CHECK(middle.lon == doctest::Approx(demo::OVERHEAD[0]).epsilon(0.01));
    CHECK(std::abs(middle.lat - demo::OVERHEAD[1]) < 0.3); // the geocentric latitude's
    for (const double t : {0.0, 150.0, 300.0, 450.0, 600.0}) {
        CAPTURE(t);
        const demo::Satellite s = demo::satellite_at(t);
        CHECK(s.alt > 695000.0);
        CHECK(s.alt < 725000.0);
        const double speed = norm(mapglobe::demo::sensor_detail::ecef(t + 0.5) -
                                  mapglobe::demo::sensor_detail::ecef(t - 0.5));
        CHECK(speed > 7300.0);
        CHECK(speed < 7700.0);
        // The camera: look degrees off straight down, to the right of the track, at right
        // angles to it; its frame's top (the camera's up) ahead along the track
        const Vec3 down = gm::surface_normal(s.lon, s.lat) * -1.0;
        CHECK(angle_between(s.forward, down) == doctest::Approx(std::abs(s.look)));
        CHECK(std::abs(dot(s.forward, s.along)) < 1e-12);
        CHECK(dot(s.forward, s.right) * s.look >= 0.0);
        CHECK(norm(cross(s.right, s.along) - gm::surface_normal(s.lon, s.lat)) < 1e-9);
    }
    CHECK(middle.heading > 190.0);
    CHECK(middle.heading < 215.0);
    CHECK(demo::look_at(0.0) == 0.0);
    CHECK(demo::look_at(60.0) == doctest::Approx(demo::MAX_LOOK));
    CHECK(demo::look_at(180.0) == doctest::Approx(-demo::MAX_LOOK));

    for (const double t : {120.0, 290.0, 333.0, 420.0}) {
        CAPTURE(t);
        const demo::Satellite s = demo::satellite_at(t);
        const auto quad = demo::footprint_at(s);
        REQUIRE(quad.size() == 4);
        // Its sides about as long as the camera's angles make them, more where it looks
        // aslant
        std::vector<Vec3> corners;
        for (const auto& c : quad) {
            corners.push_back(gm::geodetic_point(c[0], c[1], 0.0));
        }
        const auto [across, up] = demo::camera_half_angles();
        const double straight = demo::ORBIT_HEIGHT / std::cos(s.look * D);
        CHECK(norm(corners[0] - corners[3]) > 2.0 * straight * std::tan(up * D) * 0.97);
        CHECK(norm(corners[0] - corners[1]) > 2.0 * straight * std::tan(across * D) * 0.97);
        CHECK(norm(corners[0] - corners[3]) < 2.0 * straight * std::tan(up * D) * 1.3);
        // Its top ahead along the track
        CHECK(dot(corners[0] - corners[3], s.along) > 0.0);

        // The cone: its centre line the camera's, its right side along the track, and its
        // footprint the camera's frame on the ground
        const go::Item cone = std::get<go::ConeItem>(demo::sensor_objects("", t)[3].second);
        const auto placed = go::placement_of(cone);
        REQUIRE(placed);
        CHECK(angle_between(placed->frame.front, s.forward) < 1e-9);
        CHECK(std::abs(dot(placed->frame.right, s.along)) == doctest::Approx(1.0));
        gvol::Cone shape;
        shape.shape = "rectangle";
        shape.half_angles = std::get<go::ConeItem>(cone).half_angles.value();
        shape.range = std::get<go::ConeItem>(cone).range;
        const auto rings = gvol::cone_footprint(placed->frame, shape);
        REQUIRE(rings.size() == 1);
        for (const Vec3& corner : corners) {
            CHECK(nearest(rings[0], corner) < 50.0);
        }
    }
}

TEST_CASE("demo sensor: a scene's camera at the satellite's pose sees its frame on the ground") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(demo::CAMERA_WIDTH, demo::CAMERA_HEIGHT, 1.0);
    scene.set_layers({});
    scene.set_field_of_view(demo::CAMERA_FIELD);
    for (const double t : {100.0, 300.0, 345.0}) {
        CAPTURE(t);
        const demo::SensorState state = demo::sensor_state(t);
        scene.set_camera_pose(state.eye, state.forward, state.up);
        const auto quad = demo::footprint_at(demo::satellite_at(t));
        REQUIRE(quad.size() == 4);
        const double corners[4][2] = {{0.0, 0.0},
                                      {demo::CAMERA_WIDTH, 0.0},
                                      {demo::CAMERA_WIDTH, demo::CAMERA_HEIGHT},
                                      {0.0, demo::CAMERA_HEIGHT}};
        for (std::size_t k = 0; k < 4; ++k) {
            const auto seen = scene.camera.project(gm::geodetic_point(quad[k][0], quad[k][1], 0.0));
            CHECK(std::abs(seen.x - corners[k][0]) < 0.01);
            CHECK(std::abs(seen.y - corners[k][1]) < 0.01);
        }
    }
}

TEST_CASE("demo sensor: played, everything is where it would be built at that time") {
    gd::Host host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.render(device);
    for (const double t : {0.5, 150.0, 333.3, 599.9}) {
        play(scene, t);
        scene.render(device);
        for (const auto& [object_id, built] : demo::sensor_objects("", t)) {
            CAPTURE(object_id);
            CAPTURE(t);
            const go::Item& item = scene.objects.at(object_id).item;
            if (const auto* sphere = std::get_if<go::SphereItem>(&built)) {
                const auto& now = std::get<go::SphereItem>(item);
                CHECK(now.lon == sphere->lon);
                CHECK(now.lat == sphere->lat);
                CHECK(now.alt == sphere->alt);
                CHECK(now.heading == sphere->heading);
                CHECK(now.roll == sphere->roll);
            } else if (const auto* cone = std::get_if<go::ConeItem>(&built)) {
                const auto& now = std::get<go::ConeItem>(item);
                CHECK(now.lon == cone->lon);
                CHECK(now.alt == cone->alt);
                CHECK(now.azimuth == cone->azimuth);
                CHECK(now.elevation == cone->elevation);
            } else if (const auto* grid = std::get_if<go::GridItem>(&built)) {
                CHECK(same_levels(std::get<go::GridItem>(item).levels, grid->levels));
            }
        }
    }
}

TEST_CASE("demo sensor: the ground seen only grows, each cell from when it was first seen") {
    const auto start = std::chrono::steady_clock::now();
    const std::vector<float> early = demo::coverage_at(200.0);
    const double ms =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 1000.0;
    const std::vector<float> late = demo::coverage_at(demo::PASS_SECONDS);
    REQUIRE(early.size() == late.size());
    const auto [rows, cols] = demo::coverage_size();
    int seen_early = 0;
    double area_early = 0.0; // in cells at the equator
    double area_late = 0.0;
    for (std::size_t k = 0; k < early.size(); ++k) {
        const double lat =
            demo::COVERAGE_BOX[3] - (static_cast<double>(k / cols) + 0.5) * demo::COVERAGE_CELL;
        const double area = std::cos(lat * std::numbers::pi / 180.0);
        if (!std::isnan(early[k])) {
            ++seen_early;
            area_early += area;
            CHECK(late[k] == early[k]);
            CHECK(early[k] <= 200.0f / static_cast<float>(demo::PASS_SECONDS));
        }
        area_late += std::isnan(late[k]) ? 0.0 : area;
    }
    CHECK(seen_early > 1000);
    // The camera sees about as much ground each second
    CHECK(area_late > 2.5 * area_early);
    CHECK(area_late < 3.5 * area_early);
    // The whole pass's ground is inside the grid, a cell or more from its edges
    std::array<double, 4> box{180.0, 90.0, -180.0, -90.0}; // west, south, east, north
    for (int k = 0; k <= static_cast<int>(demo::PASS_SECONDS); ++k) {
        const auto quad = demo::footprint_at(demo::satellite_at(k));
        REQUIRE(quad.size() == 4);
        for (const auto& c : quad) {
            box = {std::min(box[0], c[0]), std::min(box[1], c[1]), std::max(box[2], c[0]),
                   std::max(box[3], c[1])};
        }
    }
    MESSAGE("the pass's ground: west " << box[0] << ", south " << box[1] << ", east " << box[2]
                                       << ", north " << box[3]);
    CHECK(box[0] > demo::COVERAGE_BOX[0] + 2.0 * demo::COVERAGE_CELL);
    CHECK(box[1] > demo::COVERAGE_BOX[1] + demo::COVERAGE_CELL);
    CHECK(box[2] < demo::COVERAGE_BOX[2] - 2.0 * demo::COVERAGE_CELL);
    CHECK(box[3] < demo::COVERAGE_BOX[3] - demo::COVERAGE_CELL);
    // The cell under the middle of the frame at a whole second is seen by then
    for (const int t : {50, 250, 400}) {
        CAPTURE(t);
        const demo::Satellite s = demo::satellite_at(t);
        const auto quad = demo::footprint_at(s);
        double lon = 0.0;
        double lat = 0.0;
        for (const auto& c : quad) {
            lon += 0.25 * c[0];
            lat += 0.25 * c[1];
        }
        const int row = static_cast<int>((demo::COVERAGE_BOX[3] - lat) / demo::COVERAGE_CELL);
        const int col =
            static_cast<int>((lon - demo::COVERAGE_BOX[0]) / (2.0 * demo::COVERAGE_CELL));
        REQUIRE(row >= 0);
        REQUIRE(row < rows);
        REQUIRE(col >= 0);
        REQUIRE(col < cols);
        const float level = late[static_cast<std::size_t>(row) * cols + col];
        CHECK_FALSE(std::isnan(level));
        CHECK(level <= static_cast<float>(t / demo::PASS_SECONDS));
    }
    MESSAGE("the ground seen in 200 seconds: " << seen_early << " cells, worked out in " << ms
                                               << " ms; in the pass: " << area_late / area_early
                                               << " times as much");
}
