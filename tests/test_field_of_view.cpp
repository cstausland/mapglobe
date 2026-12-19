// The camera's field of view: a setting, 40 degrees by default, 0.01 to 120; not part of the
// view, and the camera stays where it is when it changes. What measures in pixels follows
// it: a pixel's ray and the point it shows, the frame's projection, picking, looking around,
// the arrow keys and zoom_to_bbox. (Tile detail: tests/test_tiles.cpp.)

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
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

double degrees(double radians) {
    return radians * 180.0 / std::numbers::pi;
}

double tan_half(double degrees_) {
    return std::tan(degrees_ * std::numbers::pi / 360.0);
}

/// The angle between two unit vectors, in degrees.
double angle_between(Vec3 a, Vec3 b) {
    return degrees(std::atan2(norm(cross(a, b)), dot(a, b)));
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

void check_same_place(const gc::CameraState& a, const gc::CameraState& b) {
    CHECK(a.lon == b.lon);
    CHECK(a.lat == b.lat);
    CHECK(a.height == b.height);
    CHECK(a.heading == b.heading);
    CHECK(a.tilt == b.tilt);
}

} // namespace

TEST_CASE("field of view: 40 degrees by default; a setting, and the camera stays where it is") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    CHECK(scene.field_of_view() == 40.0);
    CHECK(scene.camera.fov_y == gc::DEFAULT_FIELD_OF_VIEW);
    gd::RecordingDevice device;
    scene.render(device);

    const gc::CameraState before = scene.camera.state();
    const std::optional<Vec3> middle = scene.camera.centre_ground_point();
    REQUIRE(middle);
    scene.set_field_of_view(25.0);
    CHECK(scene.field_of_view() == 25.0);
    CHECK(scene.camera.fov_y == 25.0);
    check_same_place(scene.camera.state(), before);
    CHECK(norm(*scene.camera.centre_ground_point() - *middle) < 1e-9); // the same middle

    // The next frame draws with it: the frame's tangents of the half angles
    const gd::Frame frame = scene.render(device);
    REQUIRE_FALSE(frame.passes.empty());
    const auto& uniforms = frame.passes.at(0).frame_uniforms;
    CHECK(uniforms[41] == static_cast<float>(tan_half(25.0)));
    CHECK(uniforms[40] == static_cast<float>(tan_half(25.0) * 800.0 / 600.0));
    check_same_place(scene.camera.state(), before);

    // Not part of the view: a view applied, a fly-to and a new size keep the angle
    gs::ViewState view;
    view.lon = 10.0;
    view.lat = 60.0;
    view.height = 50000.0;
    scene.apply_view_state(view);
    CHECK(scene.field_of_view() == 25.0);
    scene.fly_to(16.0, 69.0, 20000.0, 0.0, 0.0, 0.0);
    CHECK(scene.field_of_view() == 25.0);
    scene.resize(1600.0, 600.0, 2.0);
    CHECK(scene.field_of_view() == 25.0);
    const gs::SavedView saved = scene.view_state();
    scene.set_field_of_view(60.0);
    check_same_place(scene.view_state().camera, saved.camera);
}

TEST_CASE("field of view: what is refused, and the angle stays as it was") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    scene.set_field_of_view(30.0);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    for (const double wrong : {0.0, 0.00999, 120.001, 180.0, -40.0, nan, inf, -inf}) {
        CAPTURE(wrong);
        CHECK(error_of([&] { scene.set_field_of_view(wrong); }) ==
              "the field of view must be from 0.01 to 120 degrees");
        CHECK(scene.field_of_view() == 30.0);
    }
    scene.set_field_of_view(gc::MIN_FIELD_OF_VIEW);
    CHECK(scene.field_of_view() == 0.01);
    scene.set_field_of_view(gc::MAX_FIELD_OF_VIEW);
    CHECK(scene.field_of_view() == 120.0);
}

TEST_CASE("field of view: the angle from the top of the view to its bottom, the width from its "
          "shape") {
    for (const double fov : {1.0, 10.0, 40.0, 90.0, 120.0}) {
        for (const auto [width, height] :
             {std::array<double, 2>{800.0, 600.0}, std::array<double, 2>{1600.0, 900.0},
              std::array<double, 2>{600.0, 800.0}}) {
            CAPTURE(fov);
            CAPTURE(width);
            gc::GlobeCamera camera;
            camera.lon = 15.0;
            camera.lat = 67.0;
            camera.height = 1.0e6;
            camera.heading = 30.0;
            camera.tilt = 20.0;
            camera.fov_y = fov;
            camera.set_viewport(width, height, 1.0);
            const Vec3 top = camera.pixel_ray(width * 0.5, 0.0).direction;
            const Vec3 bottom = camera.pixel_ray(width * 0.5, height).direction;
            CHECK(angle_between(top, bottom) == doctest::Approx(fov).epsilon(1e-12));
            const Vec3 left = camera.pixel_ray(0.0, height * 0.5).direction;
            const Vec3 right = camera.pixel_ray(width, height * 0.5).direction;
            const double across = 2.0 * degrees(std::atan(tan_half(fov) * width / height));
            CHECK(angle_between(left, right) == doctest::Approx(across).epsilon(1e-12));

            // A pixel's ray and the point it shows agree, across the view
            int seen = 0;
            for (int i = 0; i <= 8; ++i) {
                for (int j = 0; j <= 8; ++j) {
                    const double x = width * i / 8.0;
                    const double y = height * j / 8.0;
                    const std::optional<Vec3> ground = camera.ground_point(x, y);
                    if (!ground) {
                        continue; // the sky
                    }
                    ++seen;
                    const gc::ScreenPoint at = camera.project(*ground);
                    CHECK(at.in_front);
                    CHECK(std::abs(at.x - x) < 1e-6);
                    CHECK(std::abs(at.y - y) < 1e-6);
                }
            }
            CHECK(seen > 0);
        }
    }

    // A smaller angle magnifies: what is in view spans more pixels by the ratio of the
    // tangents of the half angles, from the same place
    gc::GlobeCamera camera;
    camera.lon = 15.0;
    camera.lat = 67.0;
    camera.height = 20000.0;
    camera.set_viewport(800.0, 600.0, 1.0);
    const Vec3 near_middle = gm::geodetic_point(15.01, 67.0, 0.0);
    const double wide = camera.project(near_middle).x - 400.0;
    camera.fov_y = 10.0;
    const double narrow = camera.project(near_middle).x - 400.0;
    CHECK(narrow / wide == doctest::Approx(tan_half(40.0) / tan_half(10.0)).epsilon(1e-12));
}

TEST_CASE("field of view: picking follows it, from 1 to 120 degrees") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    for (const double fov : {1.0, 10.0, 40.0, 120.0}) {
        CAPTURE(fov);
        scene.set_field_of_view(fov);
        scene.fly_to(15.0, 67.9, 6000.0, 0.0, 60.0, 0.0);
        // A straight line in the air, 4 pixels wide, seen from x 600, y 250 to 350 (off the
        // middle, where the angle moves it): picked within 2 + 3 pixels of it
        go::ShapeItem line;
        line.interpolation = "straight";
        line.altitude_mode = "ellipsoid";
        line.width = 4.0;
        line.rings.emplace_back();
        for (const double y : {250.0, 350.0}) {
            const gc::Ray ray = scene.camera.pixel_ray(600.0, y);
            const double ground = gm::ray_ellipsoid(ray.origin, ray.direction, 0.0);
            REQUIRE(ground > 0.0);
            const gm::Geodetic g = gm::point_to_geodetic(ray.origin + ray.direction * ground * 0.8);
            line.rings[0].push_back({g.lon, g.lat, g.height});
        }
        scene.add_object(line, "line");
        scene.render(device);
        for (const double y : {260.0, 300.0, 340.0}) {
            CAPTURE(y);
            CHECK(scene.object_at(604.5, y).first == "line");
            CHECK(scene.object_at(595.5, y).first == "line");
            CHECK(scene.object_at(605.5, y).first.empty());
            CHECK(scene.object_at(594.5, y).first.empty());
        }
    }
}

TEST_CASE("field of view: looking around and the arrow keys go by the angle") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    const gc::CameraState start = scene.camera.state();

    // Looking around: a drag across the view's height turns the view by the angle
    for (const double fov : {10.0, 40.0, 90.0}) {
        CAPTURE(fov);
        scene.camera.apply_state(start);
        scene.set_field_of_view(fov);
        scene.controller.drag_look(60.0, 30.0); // a tenth of the height, a twentieth
        CHECK(gm::wrap_180(scene.camera.heading - start.heading) ==
              doctest::Approx(-fov / 10.0).epsilon(1e-12));
        CHECK(scene.camera.tilt - start.tilt == doctest::Approx(fov / 20.0).epsilon(1e-12));
    }

    // The arrow keys: a tenth of the view's height on the ground ahead, as it is seen
    std::array<double, 2> steps{};
    for (int k = 0; k < 2; ++k) {
        scene.camera.apply_state(start);
        scene.set_field_of_view(k == 0 ? 40.0 : 10.0);
        const Vec3 eye = scene.camera.eye();
        scene.controller.key_pan(0.0, 1.0);
        steps[static_cast<std::size_t>(k)] = norm(scene.camera.eye() - eye);
    }
    CHECK(steps[0] > 0.0);
    CHECK(steps[1] / steps[0] == doctest::Approx(tan_half(10.0) / tan_half(40.0)).epsilon(1e-6));
}

TEST_CASE("field of view: zoom_to_bbox fits the box at any angle") {
    TimedHost host;
    gs::GlobeScene scene(host);
    set_up(scene);
    gd::RecordingDevice device;
    const std::array<std::array<double, 2>, 4> corners = {
        {{14.0, 68.0}, {16.0, 68.0}, {14.0, 68.5}, {16.0, 68.5}}};
    std::array<double, 3> ranges{};
    int k = 0;
    for (const double fov : {10.0, 40.0, 90.0}) {
        CAPTURE(fov);
        scene.set_field_of_view(fov);
        scene.zoom_to_bbox(14.0, 68.0, 16.0, 68.5);
        host.clock += 60.0;
        scene.render(device); // the flight's end
        REQUIRE_FALSE(scene.controller.is_animating());
        double fill = 0.0;
        for (const auto& [lon, lat] : corners) {
            const gc::ScreenPoint at = scene.camera.project(gm::geodetic_point(lon, lat, 0.0));
            REQUIRE(at.in_front);
            CHECK(at.x >= 0.0);
            CHECK(at.x <= 800.0);
            CHECK(at.y >= 0.0);
            CHECK(at.y <= 600.0);
            fill = std::max({fill, std::abs(at.x - 400.0) / 400.0, std::abs(at.y - 300.0) / 300.0});
        }
        CHECK(fill > 0.8); // the box fills the view, with a margin
        ranges[static_cast<std::size_t>(k++)] = scene.controller.current_look_at().range_m;
    }
    // From farther off at a narrower angle, nearer at a wider one
    CHECK(ranges[0] > ranges[1]);
    CHECK(ranges[1] > ranges[2]);
}
