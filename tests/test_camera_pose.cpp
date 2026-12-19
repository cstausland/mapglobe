// The camera placed from outside: a roll in the eye form, a pose in ECEF kept as given
// (anywhere, beyond the largest distance or below the ground) until the user moves it,
// the first move levelling it; the camera input off; the largest distance, far out with
// more depth slices; fields of view down to 0.01 degrees; the stars' rotation from the
// application. (Not lifted above terrain: tests/test_heights.cpp.)

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace gc = mapglobe::globe_camera;
namespace gd = mapglobe::globe_device;
namespace gdepth = mapglobe::globe_depth;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gst = mapglobe::globe_stars;
using mapglobe::Mat3;
using mapglobe::Vec3;

class TimedHost : public gd::Host {
public:
    double clock = 100.0;
    double now() override { return clock; }
    double wall_time() override { return 1.7e9; }
};

class Events : public gs::SceneListener {
public:
    int changes = 0;
    int clicks = 0;
    int menus = 0;
    int double_clicks = 0;
    void view_changed() override { ++changes; }
    void empty_clicked(double /*lon*/, double /*lat*/) override { ++clicks; }
    void context_menu_requested(double /*x*/, double /*y*/, double /*lon*/, double /*lat*/,
                                bool /*on_ground*/, const std::string& /*object_id*/) override {
        ++menus;
    }
    void double_clicked(const std::string& /*object_id*/, double /*lon*/, double /*lat*/,
                        int /*modifiers*/) override {
        ++double_clicks;
    }
};

/// A scene 3 km up over Lofoten, looking north at 60 degrees from straight down.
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
}

double radians(double degrees) {
    return degrees * std::numbers::pi / 180.0;
}

Vec3 unit(Vec3 v) {
    return v / norm(v);
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

void check_same_state(const gc::CameraState& a, const gc::CameraState& b) {
    CHECK(a.lon == b.lon);
    CHECK(a.lat == b.lat);
    CHECK(a.height == b.height);
    CHECK(a.heading == b.heading);
    CHECK(a.tilt == b.tilt);
    CHECK(a.roll == b.roll);
}

/// A rolled camera's pose: 20 km up south of Lofoten, looking north-east and down, the
/// picture turned 30 degrees (its right side lowered).
gc::Pose rolled_pose() {
    gc::GlobeCamera c;
    c.lon = 15.0;
    c.lat = 67.6;
    c.height = 20000.0;
    c.heading = 20.0;
    c.tilt = 50.0;
    c.roll = 30.0;
    return c.pose();
}

void place_rolled(gs::GlobeScene& scene) {
    const gc::Pose p = rolled_pose();
    scene.set_camera_pose(p.eye, p.forward, p.cam_up);
    REQUIRE(scene.camera.roll == doctest::Approx(30.0).epsilon(1e-9));
    REQUIRE(scene.controller.placed);
}

const gd::DrawCommand* first_draw(const gd::DepthSlice& slice, int pipeline) {
    for (const gd::DrawCommand& draw : slice.draws) {
        if (draw.pipeline == pipeline) {
            return &draw;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("camera pose: a roll turns the picture about the line of sight, and a pose gives "
          "the heading, tilt and roll back") {
    struct Case {
        double heading;
        double tilt;
        double roll;
    };
    for (const Case c : {Case{30.0, 60.0, 20.0}, Case{200.0, 95.0, -45.0}, Case{0.0, 120.0, 179.0},
                         Case{350.0, 10.0, -170.0}, Case{90.0, 0.001, 30.0},
                         Case{45.0, 179.999, -60.0}, Case{120.0, 1e-7, 25.0}}) {
        CAPTURE(c.heading);
        CAPTURE(c.tilt);
        CAPTURE(c.roll);
        gc::GlobeCamera camera;
        camera.lon = 15.0;
        camera.lat = 67.0;
        camera.height = 4.0e5;
        camera.heading = c.heading;
        camera.tilt = c.tilt;
        camera.roll = c.roll;
        camera.set_viewport(800.0, 600.0, 1.0);
        const gc::Axes a = camera.axes();
        gc::GlobeCamera level = camera;
        level.roll = 0.0;
        const gc::Axes l = level.axes();

        // The same line of sight, the picture turned: the right side lowered
        CHECK(norm(a.forward - l.forward) == 0.0);
        const double r = radians(c.roll);
        CHECK(dot(a.cam_up, l.cam_up) == doctest::Approx(std::cos(r)).epsilon(1e-12));
        CHECK(dot(a.cam_up, l.right) == doctest::Approx(std::sin(r)).epsilon(1e-12));
        CHECK(dot(a.right, l.cam_up) == doctest::Approx(-std::sin(r)).epsilon(1e-12));
        CHECK(std::abs(norm(a.cam_up) - 1.0) < 1e-12);
        CHECK(std::abs(dot(a.cam_up, a.forward)) < 1e-12);
        CHECK(norm(a.right - cross(a.forward, a.cam_up)) < 1e-12);

        // The picture follows: a point seen at a pixel projects back to it, and the top
        // of the picture is the rolled up
        const gc::Ray ray = camera.pixel_ray(100.0, 50.0);
        const gc::ScreenPoint s = camera.project(ray.origin + ray.direction * 1000.0);
        CHECK(s.in_front);
        CHECK(std::abs(s.x - 100.0) < 1e-6);
        CHECK(std::abs(s.y - 50.0) < 1e-6);
        const Vec3 top = camera.pixel_ray(400.0, 0.0).direction;
        CHECK(dot(top, a.cam_up) > 0.3);

        // A pose gives the camera back
        gc::GlobeCamera back;
        back.set_pose_with_roll(camera.eye(), a.forward, a.cam_up);
        const gc::Axes b = back.axes();
        CHECK(norm(back.eye() - camera.eye()) < 1e-6);
        CHECK(norm(b.forward - a.forward) < 1e-9);
        CHECK(norm(b.cam_up - a.cam_up) < 1e-9);
        const gc::Pose pose = camera.pose();
        CHECK(norm(pose.eye - camera.eye()) == 0.0);
        CHECK(norm(pose.forward - a.forward) == 0.0);
        CHECK(norm(pose.cam_up - a.cam_up) == 0.0);
        if (c.tilt >= 1e-3) {
            CHECK(std::abs(gm::wrap_180(back.heading - c.heading)) < 1e-6);
            CHECK(back.tilt == doctest::Approx(c.tilt).epsilon(1e-9));
            CHECK(std::abs(gm::wrap_180(back.roll - c.roll)) < 1e-6);
        }
    }

    // Straight down, the heading and the roll are one turn: all heading
    gc::GlobeCamera down;
    down.heading = 10.0;
    down.tilt = 0.0;
    down.roll = 40.0;
    const gc::Axes d = down.axes();
    gc::GlobeCamera back;
    back.set_pose_with_roll(down.eye(), d.forward, d.cam_up);
    CHECK(back.roll == 0.0);
    CHECK(back.heading == doctest::Approx(50.0).epsilon(1e-9));
    CHECK(norm(back.axes().cam_up - d.cam_up) < 1e-12);

    // Unrolled, a camera is as it was: set_pose drops a roll
    back.roll = 25.0;
    back.set_pose(down.eye(), d.forward, d.cam_up, false);
    CHECK(back.roll == 0.0);

    // The state has the roll, applied in -180..180
    gc::GlobeCamera n;
    gc::CameraState state = n.state();
    CHECK(state.roll == 0.0);
    for (const auto [given, applied] :
         {std::array<double, 2>{270.0, -90.0}, std::array<double, 2>{-190.0, 170.0},
          std::array<double, 2>{180.0, -180.0}, std::array<double, 2>{-180.0, -180.0},
          std::array<double, 2>{35.5, 35.5}, std::array<double, 2>{0.0, 0.0}}) {
        CAPTURE(given);
        state.roll = given;
        n.apply_state(state);
        CHECK(n.roll == doctest::Approx(applied).epsilon(1e-12));
        CHECK(n.state().roll == n.roll);
    }
}

TEST_CASE("camera pose: set_camera_pose puts the camera where it is told, and it stays there") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    Events events;
    scene.set_listener(events);
    gd::RecordingDevice device;
    scene.render(device);

    // From the Moon's distance, far beyond the largest distance, looking at Lofoten with
    // the picture's up towards the north pole (not square to forward: made so)
    const Vec3 target = gm::geodetic_point(15.0, 67.0, 0.0);
    const Vec3 eye = gm::geodetic_point(40.0, 20.0, 3.8e8);
    const Vec3 forward = target - eye;
    const Vec3 up = {0.0, 0.0, 1.0};
    events.changes = 0;
    scene.set_camera_pose(eye, forward, up);
    CHECK(events.changes == 1);
    CHECK(scene.controller.placed);
    const gc::Pose pose = scene.camera_pose();
    CHECK(norm(pose.eye - eye) < 1e-3);
    CHECK(norm(pose.forward - unit(forward)) < 1e-12);
    CHECK(std::abs(norm(pose.cam_up) - 1.0) < 1e-12);
    CHECK(std::abs(dot(pose.cam_up, pose.forward)) < 1e-12);
    CHECK(std::abs(dot(pose.cam_up, unit(cross(forward, up)))) < 1e-12); // in their plane
    CHECK(dot(pose.cam_up, up) > 0.0);
    CHECK(scene.camera.roll != 0.0);
    const gc::ScreenPoint middle = scene.camera.project(target);
    CHECK(middle.in_front);
    CHECK(std::abs(middle.x - 400.0) < 1e-6);
    CHECK(std::abs(middle.y - 300.0) < 1e-6);

    // Frames and time leave it there: not drawn in, not turned
    const gc::CameraState placed = scene.camera.state();
    for (int k = 0; k < 3; ++k) {
        host.clock += 0.5;
        scene.render(device);
    }
    check_same_state(scene.camera.state(), placed);

    // It ends a flight and the following
    scene.fly_to(10.0, 60.0, 1.0e6, 0.0, 0.0, 2.0);
    CHECK(scene.controller.is_animating());
    scene.set_camera_pose(eye, forward, up);
    CHECK_FALSE(scene.controller.is_animating());
    go::SphereItem sphere;
    sphere.lon = 15.0;
    sphere.lat = 67.9;
    sphere.alt = 1000.0;
    sphere.altitude_mode = "ellipsoid";
    sphere.radius = 50.0;
    scene.add_object(sphere, "s");
    scene.follow_object("s", 2000.0, 0.0, 45.0, false, 0.0);
    CHECK(scene.followed_object() == "s");
    scene.set_camera_pose(eye, forward, up);
    CHECK(scene.followed_object().empty());
    check_same_state(scene.camera.state(), placed);

    // The view state has the roll, and gives the camera back
    const gs::SavedView saved = scene.view_state();
    CHECK(saved.camera.roll == scene.camera.roll);
    set_up(scene);
    CHECK(scene.camera.roll == 0.0); // a view without a roll is level
    CHECK_FALSE(scene.controller.placed);
    gs::ViewState again;
    again.lon = saved.camera.lon;
    again.lat = saved.camera.lat;
    again.height = saved.camera.height;
    again.heading = saved.camera.heading;
    again.tilt = saved.camera.tilt;
    again.roll = saved.camera.roll;
    scene.apply_view_state(again);
    CHECK(norm(scene.camera_pose().forward - pose.forward) < 1e-12);
    CHECK(norm(scene.camera_pose().cam_up - pose.cam_up) < 1e-12);
    CHECK_FALSE(scene.controller.placed); // a view applied is the user's to move

    // Looking up from below the sea, the picture upside down: as given
    const Vec3 under = gm::geodetic_point(15.0, 67.0, -200.0);
    const gm::Enu enu = gm::enu_axes(15.0, 67.0);
    scene.set_camera_pose(under, enu.up, enu.north * -1.0);
    scene.render(device);
    CHECK(norm(scene.camera.eye() - under) < 1e-6);
    CHECK(norm(scene.camera_pose().forward - enu.up) < 1e-12);
    CHECK(norm(scene.camera_pose().cam_up + enu.north) < 1e-9);
}

TEST_CASE("camera pose: what is refused, and the camera stays as it was") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    place_rolled(scene);
    const gc::CameraState before = scene.camera.state();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const Vec3 eye = gm::geodetic_point(15.0, 67.0, 1000.0);
    const Vec3 north = {0.0, 0.0, 1.0};
    const Vec3 east = {0.0, 1.0, 0.0};
    const std::string numbers = "a camera pose's values must be numbers";
    CHECK(error_of([&] { scene.set_camera_pose({nan, 0.0, 0.0}, east, north); }) == numbers);
    CHECK(error_of([&] { scene.set_camera_pose(eye, {0.0, inf, 0.0}, north); }) == numbers);
    CHECK(error_of([&] { scene.set_camera_pose(eye, east, {0.0, 0.0, -inf}); }) == numbers);
    CHECK(error_of([&] { scene.set_camera_pose(eye, {0.0, 0.0, 0.0}, north); }) ==
          "a camera pose's forward must have a length");
    const std::string along = "a camera pose's up must not lie along its forward";
    CHECK(error_of([&] { scene.set_camera_pose(eye, east, east * 3.0); }) == along);
    CHECK(error_of([&] { scene.set_camera_pose(eye, east, east * -1.0); }) == along);
    CHECK(error_of([&] { scene.set_camera_pose(eye, east, {0.0, 0.0, 0.0}); }) == along);
    check_same_state(scene.camera.state(), before);
    CHECK(scene.controller.placed);
}

TEST_CASE("camera pose: the user's first move levels the camera, looking where it looked") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    Events events;
    scene.set_listener(events);
    gd::RecordingDevice device;
    scene.render(device);

    // A click leaves it as it is
    place_rolled(scene);
    scene.pointer_press(400.0, 300.0, gc::BUTTON_LEFT, 0);
    scene.pointer_release(400.0, 300.0, gc::BUTTON_LEFT, 0);
    CHECK(events.clicks == 1);
    CHECK(scene.camera.roll == doctest::Approx(30.0).epsilon(1e-9));
    CHECK(scene.controller.placed);

    // Taken by the user: level, the line of sight kept
    const Vec3 forward = scene.camera.axes().forward;
    const Vec3 eye = scene.camera.eye();
    scene.controller.take_camera();
    CHECK(scene.camera.roll == 0.0);
    CHECK_FALSE(scene.controller.placed);
    CHECK(norm(scene.camera.axes().forward - forward) == 0.0);
    CHECK(norm(scene.camera.eye() - eye) == 0.0);

    // A drag: the first move levels it and takes hold of the ground under the cursor
    place_rolled(scene);
    scene.pointer_press(300.0, 400.0, gc::BUTTON_LEFT, 0);
    scene.pointer_move(310.0, 405.0);
    CHECK(scene.camera.roll == 0.0);
    CHECK_FALSE(scene.controller.placed);
    CHECK(norm(scene.camera.axes().forward - forward) < 1e-12);
    const std::optional<Vec3> held = scene.camera.ground_point(310.0, 405.0);
    REQUIRE(held);
    scene.pointer_move(360.0, 380.0);
    const gc::ScreenPoint now_at = scene.camera.project(*held);
    CHECK(std::abs(now_at.x - 360.0) < 0.01); // the ground goes with the cursor
    CHECK(std::abs(now_at.y - 380.0) < 0.01);
    scene.pointer_release(360.0, 380.0, gc::BUTTON_LEFT, 0);

    // A right drag (zoom), a middle drag (orbit), the wheel, the keys, a double click
    const std::vector<std::pair<std::string, std::function<void()>>> moves = {
        {"zoom drag",
         [&] {
             scene.pointer_press(400.0, 300.0, gc::BUTTON_RIGHT, 0);
             scene.pointer_move(400.0, 280.0);
             scene.pointer_release(400.0, 280.0, gc::BUTTON_RIGHT, 0);
         }},
        {"orbit drag",
         [&] {
             scene.pointer_press(400.0, 300.0, gc::BUTTON_MIDDLE, 0);
             scene.pointer_move(430.0, 300.0);
             scene.pointer_release(430.0, 300.0, gc::BUTTON_MIDDLE, 0);
         }},
        {"look drag",
         [&] {
             scene.pointer_press(400.0, 300.0, gc::BUTTON_LEFT, gc::MOD_CTRL);
             scene.pointer_move(430.0, 300.0);
             scene.pointer_release(430.0, 300.0, gc::BUTTON_LEFT, gc::MOD_CTRL);
         }},
        {"wheel", [&] { scene.wheel(400.0, 300.0, 120.0, 0); }},
        {"arrow key", [&] { CHECK(scene.key("Up", 0)); }},
        {"zoom key", [&] { CHECK(scene.key("Plus", 0)); }},
        {"double click", [&] { scene.pointer_double_click(400.0, 300.0, gc::BUTTON_LEFT, 0); }},
    };
    for (const auto& [name, move] : moves) {
        CAPTURE(name);
        place_rolled(scene);
        move();
        for (int k = 0; k < 10; ++k) {
            host.clock += 0.1;
            scene.render(device);
        }
        CHECK(scene.camera.roll == 0.0);
        CHECK_FALSE(scene.controller.placed);
    }
    // A call that moves the camera levels it too
    place_rolled(scene);
    scene.fly_to(15.0, 68.0, 5000.0, 0.0, 30.0, 0.0);
    scene.render(device);
    CHECK(scene.camera.roll == 0.0);
    CHECK_FALSE(scene.controller.placed);
}

TEST_CASE("camera pose: with the camera input off, the mouse, the wheel and the keys leave "
          "the camera alone") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    Events events;
    scene.set_listener(events);
    gd::RecordingDevice device;
    scene.render(device);
    CHECK(scene.camera_input());

    // Inertia from a drag stops when the input goes off
    scene.pointer_press(400.0, 300.0, gc::BUTTON_LEFT, 0);
    for (int k = 1; k <= 5; ++k) {
        host.clock += 0.01;
        scene.pointer_move(400.0 + 20.0 * k, 300.0);
    }
    scene.pointer_release(500.0, 300.0, gc::BUTTON_LEFT, 0);
    CHECK(scene.controller.is_animating());
    scene.set_camera_input(false);
    CHECK_FALSE(scene.camera_input());
    CHECK_FALSE(scene.controller.is_animating());

    const gc::CameraState before = scene.camera.state();
    // Drags of each button, the wheel and its Shift tilt, the camera's keys
    for (const int button : {gc::BUTTON_LEFT, gc::BUTTON_MIDDLE, gc::BUTTON_RIGHT}) {
        for (const int modifiers : {0, gc::MOD_SHIFT, gc::MOD_CTRL}) {
            scene.pointer_press(400.0, 300.0, button, modifiers);
            scene.pointer_move(450.0, 340.0);
            scene.pointer_release(450.0, 340.0, button, modifiers);
        }
    }
    scene.wheel(400.0, 300.0, 240.0, 0);
    scene.wheel(400.0, 300.0, -240.0, gc::MOD_SHIFT);
    for (const std::string name : {"Up", "Down", "Left", "Right", "Plus", "Minus", "PageUp",
                                   "PageDown", "N", "U", "R", "Escape"}) {
        CAPTURE(name);
        CHECK_FALSE(scene.key(name, 0));
        CHECK_FALSE(scene.key(name, gc::MOD_SHIFT));
    }
    for (int k = 0; k < 5; ++k) {
        host.clock += 0.1;
        scene.render(device);
    }
    check_same_state(scene.camera.state(), before);
    CHECK(events.menus == 0); // each right press was dragged

    // Clicks, double clicks and the context menu still come, and the double click does
    // not fly
    const int clicks = events.clicks;
    scene.pointer_press(400.0, 300.0, gc::BUTTON_LEFT, 0);
    scene.pointer_release(400.0, 300.0, gc::BUTTON_LEFT, 0);
    CHECK(events.clicks == clicks + 1);
    scene.pointer_double_click(400.0, 300.0, gc::BUTTON_LEFT, 0);
    scene.pointer_release(400.0, 300.0, gc::BUTTON_LEFT, 0);
    CHECK(events.double_clicks == 1);
    CHECK_FALSE(scene.controller.is_animating());
    scene.pointer_press(400.0, 300.0, gc::BUTTON_RIGHT, 0);
    scene.pointer_release(400.0, 300.0, gc::BUTTON_RIGHT, 0);
    CHECK(events.menus == 1);
    check_same_state(scene.camera.state(), before);
    CHECK(scene.key("L", 0)); // not the camera's: the lighting

    // The application still moves it, and a press does not stop its flight
    scene.fly_to(15.0, 68.0, 5000.0, 0.0, 30.0, 2.0);
    CHECK(scene.controller.is_animating());
    scene.pointer_press(400.0, 300.0, gc::BUTTON_LEFT, 0);
    scene.pointer_release(400.0, 300.0, gc::BUTTON_LEFT, 0);
    CHECK(scene.controller.is_animating());
    const gc::Pose p = rolled_pose();
    scene.set_camera_pose(p.eye, p.forward, p.cam_up);
    CHECK(scene.camera.roll == doctest::Approx(30.0).epsilon(1e-9));

    // On again: a drag moves the camera (its first move levels it)
    scene.set_camera_input(true);
    const gc::CameraState held = scene.camera.state();
    scene.pointer_press(400.0, 300.0, gc::BUTTON_LEFT, 0);
    scene.pointer_move(420.0, 320.0);
    scene.pointer_move(450.0, 340.0);
    scene.pointer_release(450.0, 340.0, gc::BUTTON_LEFT, 0);
    CHECK(scene.camera.state().lon != held.lon);
}

TEST_CASE("camera pose: the largest distance, from 2 Earth radii to 1e10 m") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    CHECK(scene.max_distance() == gc::DEFAULT_MAX_DISTANCE);
    CHECK(gc::DEFAULT_MAX_DISTANCE == 8.0 * gm::WGS84_A);

    const auto zoom_out = [&](int notches) {
        for (int k = 0; k < notches; ++k) {
            scene.wheel(400.0, 300.0, -120.0, 0);
            for (int f = 0; f < 4; ++f) {
                host.clock += 0.1;
                scene.render(device);
            }
        }
        return norm(scene.camera.eye());
    };
    // The wheel stops at it
    // (its height at the most: the largest distance less the equator's radius)
    CHECK(zoom_out(80) == doctest::Approx(gc::DEFAULT_MAX_DISTANCE).epsilon(1e-3));
    scene.set_max_distance(1.0e9);
    CHECK(scene.max_distance() == 1.0e9);
    const double far_out = zoom_out(200);
    CHECK(far_out > 10.0 * gc::DEFAULT_MAX_DISTANCE);
    CHECK(far_out <= 1.0e9 * (1.0 + 1e-9));

    // Made smaller, the camera stays beyond it; the wheel comes in from there, not jumping
    scene.set_max_distance(gc::MIN_MAX_DISTANCE);
    const double before = norm(scene.camera.eye());
    zoom_out(3);
    CHECK(norm(scene.camera.eye()) == doctest::Approx(before).epsilon(1e-9));
    scene.wheel(400.0, 300.0, 120.0, 0);
    for (int f = 0; f < 10; ++f) {
        host.clock += 0.1;
        scene.render(device);
    }
    const double nearer = norm(scene.camera.eye());
    CHECK(nearer < before);
    CHECK(nearer > 0.5 * before);

    // What is refused, and the distance stays as it was
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const double wrong : {0.0, -1.0, 1.99 * gm::WGS84_A, 1.0001e10, 1e300, nan}) {
        CAPTURE(wrong);
        CHECK(error_of([&] { scene.set_max_distance(wrong); }) ==
              "the largest distance must be from 2 Earth radii to 1e10 m");
        CHECK(scene.max_distance() == gc::MIN_MAX_DISTANCE);
    }
    scene.set_max_distance(gc::MAX_DISTANCE);
    CHECK(scene.max_distance() == 1.0e10);
}

TEST_CASE("camera pose: far out, near a spacecraft, the frame takes more depth slices") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;

    // A camera at the Moon's distance, 30 m behind a 5 m sphere, the Earth beyond it
    const Vec3 eye = gm::geodetic_point(15.0, 10.0, 3.8e8);
    const Vec3 down = unit(gm::geodetic_point(15.0, 10.0, 0.0) - eye);
    const gm::Enu enu = gm::enu_axes(15.0, 10.0);
    const gm::Geodetic at = gm::point_to_geodetic(eye + down * 30.0);
    go::SphereItem sphere;
    sphere.lon = at.lon;
    sphere.lat = at.lat;
    sphere.alt = at.height;
    sphere.altitude_mode = "ellipsoid";
    sphere.radius = 5.0;
    sphere.fill_colour = "#ffffffff";
    scene.add_object(sphere, "craft");
    scene.set_camera_pose(eye, down, enu.north);
    gd::Frame frame = scene.render(device);
    frame = scene.render(device);
    const std::vector<gd::DepthSlice>& slices = frame.passes.at(0).slices;
    REQUIRE(slices.size() == 3);
    CHECK(scene.stats.slices == 3);
    const double each = gdepth::slice_ratio(gdepth::DEPTH_RANGE, gdepth::MAX_DEPTH_RATIO, 3);
    for (std::size_t k = 0; k < slices.size(); ++k) {
        CAPTURE(k);
        CHECK(slices[k].far_plane / slices[k].near_plane <=
              each * gdepth::SLICE_MARGIN * gdepth::SLICE_MARGIN * (1.0 + 1e-9));
        const std::array<double, 2> range =
            gdepth::slice_depth_range(gdepth::DEPTH_RANGE, static_cast<int>(k), 3);
        CHECK(slices[k].depth_range == range);
        CHECK_FALSE(slices[k].clear_depth);
        if (k > 0) {
            CHECK(slices[k].cut_far == slices[k - 1].cut_near); // no gap, no overlap
        }
    }
    CHECK(slices[0].depth_range == std::array<double, 2>{2.0 / 3.0, 1.0});
    CHECK(slices[2].depth_range == std::array<double, 2>{0.0, 1.0 / 3.0});
    CHECK(slices[0].cut_far == gdepth::NO_CUT);
    CHECK(slices[2].cut_near == 0.0);
    CHECK(slices[2].near_plane > 5.0); // half the way to the sphere
    CHECK(slices[2].near_plane < 15.0);
    CHECK(slices[0].far_plane > 3.8e8 - gm::WGS84_A);
    // The Earth in the farthest, the sphere in the nearest
    CHECK(first_draw(slices[0], gd::PIPELINE_SURFACE) != nullptr);
    CHECK(first_draw(slices[2], gd::PIPELINE_MESH) != nullptr);
    CHECK(first_draw(slices[0], gd::PIPELINE_MESH) == nullptr);

    // With a depth clear between them (no depth range), each slice has the whole range
    scene.set_depth_slicing(gdepth::DEPTH_CLEAR, gdepth::MAX_DEPTH_RATIO);
    frame = scene.render(device);
    const std::vector<gd::DepthSlice>& cleared = frame.passes.at(0).slices;
    CHECK(static_cast<int>(cleared.size()) ==
          gdepth::slice_count(scene.stats.near_plane, scene.stats.far_plane,
                              gdepth::MAX_DEPTH_RATIO, gdepth::DEPTH_CLEAR));
    REQUIRE(cleared.size() >= 2);
    for (std::size_t k = 0; k < cleared.size(); ++k) {
        CHECK(cleared[k].depth_range == std::array<double, 2>{0.0, 1.0});
        CHECK(cleared[k].clear_depth == (k > 0));
        CHECK(cleared[k].far_plane / cleared[k].near_plane <=
              gdepth::MAX_DEPTH_RATIO * gdepth::SLICE_MARGIN * gdepth::SLICE_MARGIN);
    }

    // Without the sphere, one slice: the Earth alone
    scene.set_depth_slicing(gdepth::DEPTH_RANGE, gdepth::MAX_DEPTH_RATIO);
    scene.remove_object_id("craft");
    frame = scene.render(device);
    CHECK(frame.passes.at(0).slices.size() == 1);
}

TEST_CASE("camera pose: a field of view of 0.01 degrees from the Moon's distance shows the "
          "ground in detail") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.set_field_of_view(gc::MIN_FIELD_OF_VIEW);
    CHECK(scene.field_of_view() == 0.01);
    const Vec3 target = gm::geodetic_point(15.0, 68.0, 0.0);
    const Vec3 eye = gm::geodetic_point(15.0, 30.0, 3.8e8);
    scene.set_camera_pose(eye, target - eye, {0.0, 0.0, 1.0});
    for (int k = 0; k < 4; ++k) {
        scene.render(device);
    }
    // About 67 km from top to bottom (the tiles' detail: tests/test_tiles.cpp)
    const double across = 2.0 * norm(target - eye) * std::tan(radians(0.005));
    CHECK(across > 60000.0);
    CHECK(across < 70000.0);
    // A pixel's ray and back
    const gc::Ray ray = scene.camera.pixel_ray(10.0, 590.0);
    const gc::ScreenPoint s = scene.camera.project(ray.origin + ray.direction * 3.0e8);
    CHECK(std::abs(s.x - 10.0) < 1e-4);
    CHECK(std::abs(s.y - 590.0) < 1e-4);
    const std::optional<Vec3> ground = scene.camera.centre_ground_point();
    REQUIRE(ground);
    CHECK(norm(*ground - target) < 1.0);
}

TEST_CASE("camera pose: the stars' rotation from the application") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    scene.set_stars(true);
    scene.set_star_catalogue(
        gst::read_catalogue("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n"
                            "424,1 Alp UMi,37.95292,89.26417,0,0,2.02,0.60\n"));
    const auto star_row = [&](const gd::Frame& frame) {
        const gd::DepthSlice& slice = frame.passes.at(0).slices.at(0);
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            if (slice.draws[i].pipeline == gd::PIPELINE_STARS) {
                const auto first = slice.draw_uniforms.begin() +
                                   static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
                return std::vector<float>(first, first + gd::DRAW_UNIFORM_FLOATS);
            }
        }
        return std::vector<float>{};
    };
    const auto check_rotation = [&](const Mat3& m) {
        const std::vector<float> row = star_row(scene.render(device));
        REQUIRE(row.size() == gd::DRAW_UNIFORM_FLOATS);
        for (int c = 0; c < 3; ++c) {
            for (int r = 0; r < 3; ++r) {
                CHECK(row[static_cast<std::size_t>(c * 4 + r)] ==
                      doctest::Approx(m.m[r][c]).epsilon(1e-6));
            }
        }
    };
    CHECK_FALSE(scene.star_rotation().has_value());
    check_rotation(gst::j2000_to_ecef(scene.view_time()));

    // A turn about the pole by 30 degrees, and one about a tilted axis
    const double a = radians(30.0);
    Mat3 turn = Mat3::identity();
    turn.m[0][0] = std::cos(a);
    turn.m[0][1] = -std::sin(a);
    turn.m[1][0] = std::sin(a);
    turn.m[1][1] = std::cos(a);
    scene.set_star_rotation(turn);
    REQUIRE(scene.star_rotation().has_value());
    check_rotation(turn);
    const Mat3 tilted = turn * gst::j2000_to_ecef(1.0e9);
    scene.set_star_rotation(tilted);
    check_rotation(tilted);

    // What is refused, and the rotation stays as it was
    Mat3 scaled = turn;
    scaled.m[2][2] = 2.0;
    Mat3 mirrored = turn;
    mirrored.m[2][2] = -1.0;
    Mat3 sheared = turn;
    sheared.m[0][2] = 1e-3;
    Mat3 not_numbers = turn;
    not_numbers.m[1][1] = std::numeric_limits<double>::quiet_NaN();
    for (const Mat3& wrong : {scaled, mirrored, sheared, not_numbers}) {
        CHECK(error_of([&] { scene.set_star_rotation(wrong); }) ==
              "the stars' rotation must be a rotation matrix");
    }
    check_rotation(tilted);

    // Nothing: MapGlobe's own again
    scene.set_star_rotation(std::nullopt);
    CHECK_FALSE(scene.star_rotation().has_value());
    check_rotation(gst::j2000_to_ecef(scene.view_time()));
}
