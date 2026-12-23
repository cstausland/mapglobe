// Fingers on the globe (GlobeScene::touch): a tap clicks and two double click, one finger
// moves the ground with it, and two hold the ground between them (zoom, turn, move) or tilt;
// from one finger to two and back, no click and no jump; a handle under a finger; a touch
// taken away; the camera input off; following an object.

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace gc = mapglobe::globe_camera;
namespace gd = mapglobe::globe_device;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
using mapglobe::Vec3;

namespace {

class TimedHost : public gd::Host {
public:
    double clock = 100.0;
    double now() override { return clock; }
};

class Events : public gs::SceneListener {
public:
    int clicks = 0;
    int double_clicks = 0;
    int released = 0;
    void empty_clicked(double, double) override { ++clicks; }
    void double_clicked(const std::string&, double, double, int) override { ++double_clicks; }
    void handle_released(const std::string&, double, double) override { ++released; }
};

struct Touched {
    TimedHost host;
    Events events;
    gs::GlobeScene scene{host};

    explicit Touched(double tilt = 0.0, double height = 100000.0) {
        scene.set_listener(events);
        scene.resize(800, 600, 1.0);
        scene.set_layers({});
        gs::ViewState view;
        view.lon = 15.0;
        view.lat = 60.0;
        view.height = height;
        view.heading = 0.0;
        view.tilt = tilt;
        scene.apply_view_state(view);
    }
    void touch(const std::vector<gc::TouchPoint>& fingers) {
        host.clock += 0.016;
        scene.touch(fingers);
    }
    /// Two fingers from here to there, in steps, still down at the end.
    void two(const gc::TouchPoint& a, const gc::TouchPoint& b, const gc::TouchPoint& a_end,
             const gc::TouchPoint& b_end) {
        touch({a});
        touch({a, b});
        for (int k = 1; k <= 20; ++k) {
            const double s = k / 20.0;
            touch({{a.id, a.x + (a_end.x - a.x) * s, a.y + (a_end.y - a.y) * s},
                   {b.id, b.x + (b_end.x - b.x) * s, b.y + (b_end.y - b.y) * s}});
        }
    }
    Vec3 ground(double x, double y) const {
        const std::optional<Vec3> point = scene.camera.ground_point(x, y);
        REQUIRE(point);
        return *point;
    }
};

} // namespace

TEST_CASE("touch: a tap clicks, though the finger wavers, and two taps double click") {
    Touched t;
    t.touch({{7, 400, 300}});
    t.touch({{7, 404, 303}});
    t.touch({});
    CHECK(t.events.clicks == 1);
    CHECK_FALSE(t.scene.cursor_inside);
    t.host.clock += 0.1;
    t.touch({{8, 410, 296}});
    t.touch({});
    CHECK(t.events.clicks == 1);
    CHECK(t.events.double_clicks == 1);
    CHECK(t.scene.controller.flight.has_value()); // it zooms in, as the mouse's

    // Too late, or too far: two taps
    t.scene.controller.stop_animations();
    t.host.clock += 1.0;
    t.touch({{9, 410, 296}});
    t.touch({});
    t.touch({{10, 500, 296}});
    t.touch({});
    t.host.clock += 1.0;
    t.touch({{11, 500, 296}});
    t.touch({});
    CHECK(t.events.clicks == 4);
    CHECK(t.events.double_clicks == 1);
}

TEST_CASE("touch: one finger takes the ground with it") {
    Touched t;
    const Vec3 held = t.ground(400, 300);
    t.touch({{1, 400, 300}});
    for (int k = 1; k <= 10; ++k) {
        t.touch({{1, 400.0 + 10.0 * k, 300.0 - 5.0 * k}});
    }
    CHECK(norm(t.ground(500, 250) - held) < 1.0);
    t.host.clock += 0.5; // still, so nothing glides on
    t.touch({});
    CHECK(t.events.clicks == 0);
}

TEST_CASE("touch: two fingers hold the ground between them") {
    SUBCASE("parting, they zoom in as they part") {
        Touched t;
        const Vec3 held = t.ground(300, 200);
        t.two({1, 250, 200}, {2, 350, 200}, {1, 200, 200}, {2, 400, 200});
        CHECK(t.scene.camera.height == doctest::Approx(50000.0).epsilon(0.02));
        CHECK(norm(t.ground(300, 200) - held) < 5.0);
        CHECK(std::abs(gm::wrap_180(t.scene.camera.heading)) < 0.5); // the trackball's
    }
    SUBCASE("moving, the ground moves with them") {
        Touched t;
        const Vec3 held = t.ground(300, 300);
        t.two({1, 250, 300}, {2, 350, 300}, {1, 370, 340}, {2, 470, 340});
        CHECK(norm(t.ground(420, 340) - held) < 5.0);
        CHECK(t.scene.camera.height == doctest::Approx(100000.0).epsilon(1e-3));
    }
    SUBCASE("turning, the ground turns the same way, once they mean it") {
        Touched t;
        const Vec3 held = t.ground(400, 300);
        const auto turned = [&](double degrees) {
            const double a = degrees * 3.14159265358979 / 180.0;
            t.touch({{1, 400 - 100 * std::cos(a), 300 - 100 * std::sin(a)},
                     {2, 400 + 100 * std::cos(a), 300 + 100 * std::sin(a)}});
        };
        t.touch({{1, 300, 300}});
        for (int k = 0; k <= 9; ++k) {
            turned(k);
        }
        CHECK(gm::wrap_180(t.scene.camera.heading) == doctest::Approx(0.0).epsilon(1e-6));
        // Clockwise on the screen (its y is down): the heading goes the other way
        for (int k = 10; k <= 50; ++k) {
            turned(k);
        }
        CHECK(gm::wrap_180(t.scene.camera.heading) == doctest::Approx(-39.0).epsilon(0.05));
        CHECK(norm(t.ground(400, 300) - held) < 5.0);
    }
    SUBCASE("up together, they tilt, and down again") {
        Touched t;
        t.two({1, 350, 400}, {2, 450, 400}, {1, 350, 250}, {2, 450, 250});
        const double tilt = t.scene.camera.tilt;
        CHECK(tilt > 30.0);
        CHECK(tilt < 60.0);
        t.touch({});
        t.two({1, 350, 250}, {2, 450, 250}, {1, 350, 350}, {2, 450, 350});
        CHECK(t.scene.camera.tilt < tilt - 15.0);
    }
}

TEST_CASE("touch: from one finger to two and back, without a click or a jump") {
    Touched t;
    t.touch({{1, 300, 300}});
    t.touch({{1, 300, 300}, {2, 500, 300}});
    t.touch({{1, 250, 300}, {2, 550, 300}});
    const double height = t.scene.camera.height;
    CHECK(height < 100000.0);
    // The first is lifted: the other goes on with the ground under it
    const Vec3 held = t.ground(550, 300);
    t.touch({{2, 550, 300}});
    CHECK(norm(t.ground(550, 300) - held) < 1e-3);
    t.touch({{2, 600, 330}});
    CHECK(norm(t.ground(600, 330) - held) < 1.0);
    CHECK(t.scene.camera.height == doctest::Approx(height).epsilon(1e-6));
    t.host.clock += 0.5;
    t.touch({});
    // Two fingers, down and up again without moving
    t.touch({{3, 300, 300}, {4, 500, 300}});
    t.touch({});
    CHECK(t.events.clicks == 0);
    CHECK_FALSE(t.scene.controller.is_dragging());
}

TEST_CASE("touch: a handle under the finger is dragged, and others wait") {
    Touched t;
    t.scene.set_handles({{"h", 15.0, 60.0, "#ff0000"}});
    const gc::CameraState before = t.scene.camera.state();
    t.touch({{1, 400, 300}});
    t.touch({{1, 450, 300}});
    t.touch({{1, 450, 300}, {2, 600, 300}});
    t.touch({{1, 460, 300}, {2, 700, 300}});
    CHECK(t.scene.handle_drag_active());
    CHECK(t.scene.camera.state().height == before.height);
    CHECK(t.scene.camera.state().lon == before.lon);
    t.touch({});
    CHECK(t.events.released == 1);

    // Taken away by the platform: nothing was let go
    t.touch({{3, 460, 300}});
    t.touch({{3, 500, 300}});
    t.scene.touch_cancel();
    CHECK(t.events.released == 1);
    CHECK_FALSE(t.scene.handle_drag_active());
}

TEST_CASE("touch: taken away, it ends without a click") {
    Touched t;
    t.touch({{1, 400, 300}});
    t.scene.touch_cancel();
    CHECK(t.events.clicks == 0);
    CHECK_FALSE(t.scene.controller.is_dragging());
    t.touch({{1, 400, 300}});
    t.touch({});
    CHECK(t.events.clicks == 1);
}

TEST_CASE("touch: two taps told of late are timed by when they were") {
    Touched t;
    const std::vector<gc::TouchPoint> finger = {{1, 400.0, 300.0}};
    const auto tap = [&](double told, double when) {
        t.host.clock = told;
        t.scene.touch(finger, when);
        t.scene.touch({}, when + 0.05);
    };
    tap(101.0, 100.0);
    tap(102.0, 100.2); // told of a second later, but quick
    CHECK(t.events.double_clicks == 1);
    tap(110.0, 105.0);
    tap(110.1, 106.0); // told of at once, but slow
    CHECK(t.events.double_clicks == 1);
}

TEST_CASE("touch: with the camera input off, a tap still clicks and the camera stays") {
    Touched t;
    t.scene.set_camera_input(false);
    const gc::CameraState before = t.scene.camera.state();
    t.two({1, 250, 200}, {2, 350, 200}, {1, 200, 200}, {2, 400, 200});
    t.touch({});
    t.touch({{1, 400, 300}});
    t.touch({{1, 500, 300}});
    t.touch({});
    CHECK(t.scene.camera.state().height == before.height);
    CHECK(t.scene.camera.state().lon == before.lon);
    CHECK(t.events.clicks == 0);
    t.touch({{1, 400, 300}});
    t.touch({});
    CHECK(t.events.clicks == 1);
}

TEST_CASE("touch: two fingers zoom to a followed object, and go on following it") {
    Touched t;
    go::SphereItem ball;
    ball.lon = 15.0;
    ball.lat = 60.0;
    ball.alt = 1000.0;
    ball.radius = 100.0;
    t.scene.add_object(ball, "ball");
    t.scene.follow_object("ball", 20000.0, 0.0, 30.0, false, 0.0);
    REQUIRE(t.scene.controller.follow);
    t.two({1, 250, 200}, {2, 350, 200}, {1, 200, 200}, {2, 400, 200});
    REQUIRE(t.scene.controller.follow);
    CHECK(t.scene.controller.follow->range_m == doctest::Approx(10000.0).epsilon(1e-6));
    t.touch({});
    t.two({1, 350, 400}, {2, 450, 400}, {1, 350, 300}, {2, 450, 300});
    REQUIRE(t.scene.controller.follow);
    CHECK(t.scene.controller.follow->tilt > 45.0);
}

TEST_CASE("touch: two fingers on the sky zoom without ground to hold") {
    Touched t(120.0, 5000.0);
    REQUIRE_FALSE(t.scene.camera.ground_point(400, 100));
    t.two({1, 350, 100}, {2, 450, 100}, {1, 300, 100}, {2, 500, 100});
    CHECK(t.scene.camera.height == doctest::Approx(2500.0).epsilon(0.02));
}
