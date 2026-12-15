// The camera following an object: it keeps its range, heading and tilt to the object's
// origin as the object moves (north kept, or turning with it), with no lag; orbiting and
// zooming go round the object; the way there; what ends the following; what is refused.

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>

namespace {

namespace gc = mapglobe::globe_camera;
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

/// A scene 3 km up over Lofoten, looking north, with a sphere 1 km up ahead.
void set_up(gs::GlobeScene& scene) {
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gs::ViewState view;
    view.lon = 15.0;
    view.lat = 67.85;
    view.height = 3000.0;
    view.heading = 0.0;
    view.tilt = 60.0;
    scene.apply_view_state(view);
    go::SphereItem sphere;
    sphere.lon = 15.0;
    sphere.lat = 67.9;
    sphere.alt = 1000.0;
    sphere.altitude_mode = "ellipsoid";
    sphere.radius = 50.0;
    scene.add_object(sphere, "s");
}

/// The camera is where the LookAt puts it, and the point is at the middle of the view;
/// as seen from the point, its heading is the LookAt's but for the roll the camera drops
/// (the point's up is not the eye's: a turn of the order of the range over the Earth's
/// radius, squared).
void check_looking(const gs::GlobeScene& scene, const gc::LookAt& look) {
    const gc::Pose pose = gc::pose_from_look_at(look);
    CHECK(norm(scene.camera.eye() - pose.eye) < 1e-6);
    const gc::ScreenPoint at =
        scene.camera.project(gm::geodetic_point(look.lon, look.lat, look.height));
    CHECK(at.in_front);
    CHECK(std::abs(at.x - 400.0) < 1e-7);
    CHECK(std::abs(at.y - 300.0) < 1e-7);
    const gc::LookAt seen =
        scene.camera.look_at(gm::geodetic_point(look.lon, look.lat, look.height));
    CHECK(std::abs(gm::wrap_180(seen.heading - look.heading)) < 1e-4);
    CHECK(seen.tilt == doctest::Approx(look.tilt).epsilon(1e-9));
    CHECK(seen.range_m == doctest::Approx(look.range_m).epsilon(1e-9));
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("follow: the camera keeps its range, heading and tilt as the object moves") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.render(device);
    CHECK(scene.followed_object().empty());

    scene.follow_object("s", 2000.0, 30.0, 60.0, false, 0.0);
    CHECK(scene.followed_object() == "s");
    check_looking(scene, {15.0, 67.9, 1000.0, 30.0, 60.0, 2000.0});
    scene.render(device);
    check_looking(scene, {15.0, 67.9, 1000.0, 30.0, 60.0, 2000.0});

    // Moved and turned: the camera takes the object's place at the next frame, north kept
    scene.set_object_pose("s", {15.2, 68.1, 1500.0, 90.0, 0.0, 0.0});
    scene.render(device);
    check_looking(scene, {15.2, 68.1, 1500.0, 30.0, 60.0, 2000.0});
    scene.set_object_pose("s", {-170.0, -40.0, 9000.0, 200.0, 0.0, 0.0});
    scene.render(device);
    check_looking(scene, {-170.0, -40.0, 9000.0, 30.0, 60.0, 2000.0});
    CHECK(scene.followed_object() == "s");

    // A frame with nothing moved leaves the camera as it is
    const gc::CameraState before = scene.camera.state();
    scene.render(device);
    CHECK(scene.camera.state().lon == before.lon);
    CHECK(scene.camera.state().height == before.height);
    CHECK(scene.camera.state().heading == before.heading);

    // Turning with the object: the heading counts from the object's
    scene.follow_object("s", 500.0, 10.0, 45.0, true, 0.0);
    check_looking(scene, {-170.0, -40.0, 9000.0, 210.0, 45.0, 500.0});
    scene.set_object_pose("s", {-170.01, -40.0, 9000.0, 300.0, 0.0, 0.0});
    scene.render(device);
    check_looking(scene, {-170.01, -40.0, 9000.0, 310.0, 45.0, 500.0});

    // From far off and low it is still at the middle (with the roll dropped as such, it
    // would be pixels off), the eye where the LookAt puts it
    scene.follow_object("s", 800000.0, 30.0, 70.0, false, 0.0);
    const Vec3 origin = gm::geodetic_point(-170.01, -40.0, 9000.0);
    const gc::ScreenPoint far = scene.camera.project(origin);
    CHECK(std::abs(far.x - 400.0) < 1e-7);
    CHECK(std::abs(far.y - 300.0) < 1e-7);
    const gc::Pose pose = gc::pose_from_look_at({-170.01, -40.0, 9000.0, 30.0, 70.0, 800000.0});
    CHECK(norm(scene.camera.eye() - pose.eye) < 1e-6);
    CHECK(norm(scene.camera.axes().forward - pose.forward) < 1e-12);
}

TEST_CASE("follow: unset, the range, heading and tilt are as the camera sees the object") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    const Vec3 origin = gm::geodetic_point(15.0, 67.9, 1000.0);
    const gc::LookAt seen = scene.camera.look_at(origin);
    scene.follow_object("s", std::nullopt, std::nullopt, std::nullopt, false, 0.0);
    REQUIRE(scene.controller.follow);
    CHECK(scene.controller.follow->heading == doctest::Approx(seen.heading));
    CHECK(scene.controller.follow->tilt == doctest::Approx(seen.tilt));
    CHECK(scene.controller.follow->range_m == doctest::Approx(seen.range_m));
    check_looking(scene, {15.0, 67.9, 1000.0, seen.heading, seen.tilt, seen.range_m});

    // Turning: the heading as seen less the object's
    scene.set_object_pose("s", {15.0, 67.9, 1000.0, 50.0, 0.0, 0.0});
    const gc::LookAt now = scene.camera.look_at(origin);
    scene.follow_object("s", std::nullopt, std::nullopt, 20.0, true, 0.0);
    CHECK(gm::wrap_180(scene.controller.follow->heading - (now.heading - 50.0)) ==
          doctest::Approx(0.0).epsilon(1e-9));
    check_looking(scene, {15.0, 67.9, 1000.0, now.heading, 20.0, now.range_m});

    // A label on the ground is followed on the ground under it
    go::LabelItem label;
    label.lon = 15.1;
    label.lat = 67.95;
    label.text = "here";
    scene.add_object(label, "l");
    scene.follow_object("l", 800.0, 0.0, 30.0, false, 0.0);
    const double ground = scene.controller.ground_height(15.1, 67.95);
    check_looking(scene, {15.1, 67.95, ground, 0.0, 30.0, 800.0});
}

TEST_CASE("follow: orbiting and zooming go round the object") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.follow_object("s", 2000.0, 30.0, 60.0, false, 0.0);
    scene.render(device);

    // A middle drag: the heading turns by half a turn for the view's width, the tilt by a
    // quarter for its height
    scene.pointer_press(100.0, 100.0, gc::BUTTON_MIDDLE, 0);
    scene.pointer_move(200.0, 100.0);
    scene.pointer_move(200.0, 160.0);
    scene.pointer_release(200.0, 160.0, gc::BUTTON_MIDDLE, 0);
    CHECK(scene.followed_object() == "s");
    REQUIRE(scene.controller.follow);
    CHECK(scene.controller.follow->heading == doctest::Approx(30.0 + 22.5));
    CHECK(scene.controller.follow->tilt == doctest::Approx(60.0 - 9.0));
    check_looking(scene, {15.0, 67.9, 1000.0, 52.5, 51.0, 2000.0});
    // Shift and the left button too; up to max_orbit_tilt
    scene.pointer_press(100.0, 100.0, gc::BUTTON_LEFT, gc::MOD_SHIFT);
    scene.pointer_move(100.0, 0.0);
    scene.pointer_move(100.0, -400.0);
    scene.pointer_release(100.0, -400.0, gc::BUTTON_LEFT, gc::MOD_SHIFT);
    CHECK(scene.controller.follow->tilt == doctest::Approx(scene.controller.max_orbit_tilt));
    // Shift and the arrows; shift and the wheel
    scene.key("Left", gc::MOD_SHIFT);
    CHECK(scene.controller.follow->heading == doctest::Approx(52.5 - 10.0));
    scene.wheel(400.0, 300.0, -120.0, gc::MOD_SHIFT);
    CHECK(scene.controller.follow->tilt == doctest::Approx(scene.controller.max_orbit_tilt - 5.0));
    check_looking(scene, {15.0, 67.9, 1000.0, 42.5, scene.controller.max_orbit_tilt - 5.0, 2000.0});

    // The wheel: the range shrinks by exp(0.3) a notch, toward the object wherever the
    // pointer is
    scene.wheel(100.0, 500.0, 120.0, 0);
    for (int i = 0; i < 60; ++i) {
        host.clock += 1.0 / 60.0;
        scene.render(device);
    }
    CHECK(scene.controller.follow->range_m == doctest::Approx(2000.0 * std::exp(-0.3)));
    check_looking(scene, {15.0, 67.9, 1000.0, 42.5, scene.controller.max_orbit_tilt - 5.0,
                          2000.0 * std::exp(-0.3)});
    // A right drag, up: in; a right double click: twice as far
    const double range = scene.controller.follow->range_m;
    scene.pointer_press(300.0, 300.0, gc::BUTTON_RIGHT, 0);
    scene.pointer_move(300.0, 250.0);
    scene.pointer_release(300.0, 250.0, gc::BUTTON_RIGHT, 0);
    CHECK(scene.controller.follow->range_m == doctest::Approx(range * std::exp(-0.5)));
    scene.pointer_double_click(300.0, 250.0, gc::BUTTON_RIGHT, 0);
    for (int i = 0; i < 60; ++i) {
        host.clock += 1.0 / 60.0;
        scene.render(device);
    }
    CHECK(scene.controller.follow->range_m == doctest::Approx(range * std::exp(-0.5) * 2.0));
    CHECK(scene.followed_object() == "s");
    // No nearer than min_height
    scene.wheel(400.0, 300.0, 120.0 * 100, 0);
    for (int i = 0; i < 120; ++i) {
        host.clock += 1.0 / 60.0;
        scene.render(device);
    }
    CHECK(scene.controller.follow->range_m == doctest::Approx(scene.camera.min_height));
}

TEST_CASE("follow: the way there, to where the object is then") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.render(device);
    const gc::LookAt start = scene.controller.current_look_at();
    scene.follow_object("s", 2000.0, 30.0, 60.0, false, 2.0);
    REQUIRE(scene.controller.follow);
    REQUIRE(scene.controller.follow->arrival);
    CHECK(scene.controller.is_animating());
    const gc::Flight way = *scene.controller.follow->arrival;
    CHECK(way.start.lon == start.lon);
    CHECK(way.start.range_m == start.range_m);
    CHECK(way.duration == 2.0);

    // Half way, with the object moved: between the start and where the object is then
    scene.set_object_pose("s", {15.1, 67.95, 1200.0, 0.0, 0.0, 0.0});
    host.clock += 1.0;
    scene.render(device);
    const gc::LookAt end = {15.1, 67.95, 1200.0, 30.0, 60.0, 2000.0};
    const gc::LookAt middle = gc::interpolate_look_at(start, end, 0.5, way.hop_range);
    CHECK(norm(scene.camera.eye() - gc::pose_from_look_at(middle).eye) < 1e-6);
    // Orbiting on the way changes where it ends, not where it is now
    scene.key("Left", gc::MOD_SHIFT);
    CHECK(norm(scene.camera.eye() - gc::pose_from_look_at(middle).eye) < 1e-6);
    host.clock += 1.0;
    scene.render(device);
    CHECK_FALSE(scene.controller.follow->arrival);
    CHECK_FALSE(scene.controller.is_animating());
    check_looking(scene, {15.1, 67.95, 1200.0, 20.0, 60.0, 2000.0});

    // duration < 0 chooses one, as a fly-to does
    scene.follow_object("s", 2000.0, 30.0, 60.0, false, -1.0);
    REQUIRE(scene.controller.follow->arrival);
    CHECK(scene.controller.follow->arrival->duration > 0.0);
}

TEST_CASE("follow: what ends it, and what does not") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.controller.inertia_enabled = false; // a pan stops where it is let go
    const auto follow = [&] {
        scene.follow_object("s", 2000.0, 30.0, 60.0, false, 0.0);
        scene.render(device);
        REQUIRE(scene.followed_object() == "s");
    };

    // A click does not; a drag does, and pans from where the camera is
    follow();
    scene.pointer_press(400.0, 400.0, gc::BUTTON_LEFT, 0);
    scene.pointer_move(401.0, 401.0);
    scene.pointer_release(401.0, 401.0, gc::BUTTON_LEFT, 0);
    CHECK(scene.followed_object() == "s");
    const gc::CameraState before = scene.camera.state();
    scene.pointer_press(400.0, 400.0, gc::BUTTON_LEFT, 0);
    scene.pointer_move(400.0, 450.0);
    scene.pointer_release(400.0, 450.0, gc::BUTTON_LEFT, 0);
    CHECK(scene.followed_object().empty());
    CHECK(scene.camera.state().lat != before.lat);
    // Moving the object no longer moves the camera
    const gc::CameraState after = scene.camera.state();
    scene.set_object_pose("s", {15.1, 67.95, 1200.0, 0.0, 0.0, 0.0});
    scene.render(device);
    CHECK(scene.camera.state().lon == after.lon);
    CHECK(scene.camera.state().lat == after.lat);
    scene.set_object_pose("s", {15.0, 67.9, 1000.0, 0.0, 0.0, 0.0});

    // Looking around
    follow();
    scene.pointer_press(400.0, 400.0, gc::BUTTON_LEFT, gc::MOD_CTRL);
    scene.pointer_move(450.0, 400.0);
    CHECK(scene.followed_object().empty());
    scene.pointer_release(450.0, 400.0, gc::BUTTON_LEFT, gc::MOD_CTRL);
    // The arrow keys, alone and with ctrl
    follow();
    scene.key("Up", 0);
    CHECK(scene.followed_object().empty());
    follow();
    scene.key("Right", gc::MOD_CTRL);
    CHECK(scene.followed_object().empty());
    // A fly-to, and a double click; N, U and R
    follow();
    scene.fly_to(10.0, 60.0, 5000.0, 0.0, 0.0, 0.0);
    CHECK(scene.followed_object().empty());
    follow();
    scene.pointer_double_click(400.0, 400.0, gc::BUTTON_LEFT, 0);
    CHECK(scene.followed_object().empty());
    for (const char* name : {"N", "U", "R"}) {
        follow();
        scene.key(name, 0);
        CHECK(scene.followed_object().empty());
    }
    // A view state; Escape; stop_following, the camera staying
    follow();
    scene.apply_view_state({});
    CHECK(scene.followed_object().empty());
    follow();
    scene.key("Escape", 0);
    CHECK(scene.followed_object().empty());
    follow();
    const gc::CameraState here = scene.camera.state();
    scene.stop_following();
    CHECK(scene.followed_object().empty());
    CHECK_FALSE(scene.controller.follow);
    scene.render(device);
    CHECK(scene.camera.state().lon == here.lon);
    CHECK(scene.camera.state().height == here.height);

    // Removing the object; making it again without a pose (at the next frame)
    follow();
    scene.remove_object_id("s");
    CHECK(scene.followed_object().empty());
    CHECK_FALSE(scene.controller.follow);
    set_up(scene);
    follow();
    go::ShapeItem line;
    line.rings = {{{15.0, 67.9, 0.0}, {15.1, 67.9, 0.0}}};
    scene.add_object(line, "s");
    scene.render(device);
    CHECK(scene.followed_object().empty());
    CHECK_FALSE(scene.controller.follow);
    // Made again with a pose: still followed, where it is now
    scene.remove_object_id("s");
    set_up(scene);
    follow();
    go::SphereItem again = std::get<go::SphereItem>(scene.objects.at("s").item);
    again.lon = 15.05;
    scene.add_object(again, "s");
    scene.render(device);
    CHECK(scene.followed_object() == "s");
    check_looking(scene, {15.05, 67.9, 1000.0, 30.0, 60.0, 2000.0});
}

TEST_CASE("follow: what is refused, and the following stays as it was") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    go::ShapeItem line;
    line.rings = {{{15.0, 67.9, 0.0}, {15.1, 67.9, 0.0}}};
    scene.add_object(line, "line");
    scene.follow_object("s", 2000.0, 30.0, 60.0, false, 0.0);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    CHECK(error_of([&] { scene.follow_object("none"); }) == "there is no object none");
    CHECK(error_of([&] { scene.follow_object("line"); }) ==
          "only an object with a pose can be followed: a model, a sphere, a cone or a label");
    for (const double range : {0.0, -1.0, nan, inf}) {
        CHECK(error_of([&] { scene.follow_object("s", range); }) ==
              "the range must be a number above 0");
    }
    for (const double heading : {nan, inf}) {
        CHECK(error_of([&] { scene.follow_object("s", 100.0, heading); }) ==
              "the heading must be a number");
    }
    for (const double tilt : {-1.0, 175.5, nan}) {
        CHECK(error_of([&] { scene.follow_object("s", 100.0, 0.0, tilt); }) ==
              "the tilt must be from 0 to 175");
    }
    CHECK(scene.followed_object() == "s");
    REQUIRE(scene.controller.follow);
    CHECK(scene.controller.follow->range_m == 2000.0);
    CHECK(scene.controller.follow->heading == 30.0);
}
