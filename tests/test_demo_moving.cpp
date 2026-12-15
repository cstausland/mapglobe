// The demo's moving aircraft (tools/demo_moving.hpp), played as the demo plays them: built
// once, then set_object_poses and set_object_ranges at each tick, everything is where it
// would be built at that time; the trails end at their aircraft; the aircraft bank into
// their turns; the camera following one keeps it at the middle.

#include "../tools/demo_moving.hpp"

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>

#include <doctest/doctest.h>

#include <cmath>
#include <numbers>
#include <string>

namespace {

namespace demo = mapglobe::demo;
namespace gd = mapglobe::globe_device;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
using mapglobe::Vec3;

class TimedHost : public gd::Host {
public:
    double clock = 100.0;
    double now() override { return clock; }
    double wall_time() override { return 1.7e9; }
};

void set_up(gs::GlobeScene& scene) {
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gs::ViewState view;
    view.lon = demo::MOVING_VIEW[0];
    view.lat = demo::MOVING_VIEW[1];
    view.height = demo::MOVING_VIEW[2];
    view.heading = demo::MOVING_VIEW[3];
    view.tilt = demo::MOVING_VIEW[4];
    scene.apply_view_state(view);
    for (const auto& [object_id, item] : demo::moving_objects("", 0.0)) {
        scene.add_object(item, object_id);
    }
}

void play(gs::GlobeScene& scene, double t) {
    const demo::MovingState state = demo::moving_state(t);
    scene.set_object_poses(state.ids, state.poses);
    scene.set_object_ranges(state.trails, state.froms, state.tos);
}

} // namespace

TEST_CASE("demo moving: played, everything is where it would be built at that time") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.render(device);
    for (const double t : {0.5, 150.0, 333.3, 599.9}) {
        play(scene, t);
        scene.render(device);
        for (const auto& [object_id, built] : demo::moving_objects("", t)) {
            CAPTURE(object_id);
            CAPTURE(t);
            const go::Item& item = scene.objects.at(object_id).item;
            if (const auto* sphere = std::get_if<go::SphereItem>(&built)) {
                const auto& now = std::get<go::SphereItem>(item);
                CHECK(now.lon == sphere->lon);
                CHECK(now.lat == sphere->lat);
                CHECK(now.alt == sphere->alt);
                CHECK(now.heading == sphere->heading);
                CHECK(now.pitch == sphere->pitch);
                CHECK(now.roll == sphere->roll);
            } else if (const auto* cone = std::get_if<go::ConeItem>(&built)) {
                const auto& now = std::get<go::ConeItem>(item);
                CHECK(now.lon == cone->lon);
                CHECK(now.alt == cone->alt);
                CHECK(now.azimuth == cone->azimuth);
                CHECK(now.elevation == cone->elevation);
            } else if (const auto* label = std::get_if<go::LabelItem>(&built)) {
                const auto& now = std::get<go::LabelItem>(item);
                CHECK(now.lon == label->lon);
                CHECK(now.lat == label->lat);
                CHECK(now.alt == label->alt);
            } else {
                const auto& now = std::get<go::ShapeItem>(item);
                CHECK(now.shown == std::get<go::ShapeItem>(built).shown);
                CHECK(now.shown[1] == t);
            }
        }
    }
}

TEST_CASE("demo moving: the trails end at their aircraft, which bank into their turns") {
    const auto objects = demo::moving_objects("", 0.0); // trail, body, sensor, label each
    for (std::size_t i = 0; i < std::size(demo::LOOPS); ++i) {
        const demo::Loop& loop = demo::LOOPS[i];
        CAPTURE(loop.name);
        const auto& trail = std::get<go::ShapeItem>(objects[4 * i].second);
        REQUIRE(trail.measures.size() == trail.rings[0].size());
        for (const double t : {10.0, 10.5, 250.25, 599.5}) {
            // Between the trail's points a second apart, the aircraft is on its chord to
            // within the curve's sag (a metre or two in the tightest turns)
            const auto k = static_cast<std::size_t>(std::floor(t));
            const double f = t - static_cast<double>(k);
            const go::GeoPoint& a = trail.rings[0][k];
            const go::GeoPoint& b = trail.rings[0][k + 1];
            const Vec3 end = gm::geodetic_point(a[0], a[1], a[2]) * (1.0 - f) +
                             gm::geodetic_point(b[0], b[1], b[2]) * f;
            const demo::Flying at = demo::flying_at(i, t);
            CHECK(norm(gm::geodetic_point(at.lon, at.lat, at.alt) - end) < 3.0);
        }
        // An ellipse is flown one way round: banked that way all along it (clockwise: the
        // right wing down, a positive roll)
        if (!loop.eight) {
            for (double t = 0.0; t < demo::PLAY_SECONDS; t += 7.0) {
                const demo::Flying at = demo::flying_at(i, t);
                CHECK((loop.reversed ? -at.roll : at.roll) > 0.0);
                CHECK(std::abs(at.roll) <= 60.0);
            }
        }
    }
    // Heron flies a circle of 10 km at 90 m/s, anticlockwise: banked as a coordinated turn
    // is, atan(v^2 / (r g)), to the left
    const double bank = std::atan(90.0 * 90.0 / (10000.0 * 9.81)) * 180.0 / std::numbers::pi;
    for (const double t : {0.0, 100.0, 400.0}) {
        CHECK(demo::flying_at(4, t).roll == doctest::Approx(-bank).epsilon(0.05));
        CHECK(std::abs(demo::flying_at(4, t).pitch) < 2.0);
    }
}

TEST_CASE("demo moving: the camera following an aircraft keeps it at the middle") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    const std::string name = demo::LOOPS[0].name;
    scene.follow_object(name, demo::FOLLOW_RANGE, demo::FOLLOW_HEADING, demo::FOLLOW_TILT, true,
                        0.0);
    for (const double t : {0.0, 30.0, 31.0, 200.0}) {
        play(scene, t);
        scene.render(device);
        REQUIRE(scene.followed_object() == name);
        const demo::Flying at = demo::flying_at(0, t);
        const Vec3 origin = gm::geodetic_point(at.lon, at.lat, at.alt);
        const auto seen = scene.camera.project(origin);
        CHECK(std::abs(seen.x - 400.0) < 1e-6);
        CHECK(std::abs(seen.y - 300.0) < 1e-6);
        CHECK(norm(scene.camera.eye() - origin) == doctest::Approx(demo::FOLLOW_RANGE));
    }
}
