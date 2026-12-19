// A globe drawn off the screen: frames at a stated size from a camera the test places, their
// colour, and each pixel's distance from the eye: to the ground straight below, to a mesh
// in front of it (against each pixel's ray through the mesh's planes), within the depth
// buffer's precision; infinite where nothing is; lines and points left out. Needs a GPU:
// where no QRhi can be made, it says so and stops.

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>
#include <mapglobe/qt/offscreen_globe.hpp>

#include <doctest/doctest.h>

#include <QImage>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {

namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gt = mapglobe::globe_tiles;
namespace mq = mapglobe::qt;
using mapglobe::Vec3;

constexpr double DEG = std::numbers::pi / 180.0;
constexpr double HEIGHT = 1.0e6; // the camera's, over 0, 0

/// The camera HEIGHT over 0, 0 looking straight down, north up.
void look_down(mq::OffscreenGlobe& globe) {
    globe.view().set_camera_pose({gm::WGS84_A + HEIGHT, 0.0, 0.0}, {-1.0, 0.0, 0.0},
                                 {0.0, 0.0, 1.0});
}

/// The ray from the eye through a pixel's centre (row 0 at the top), of unit length.
Vec3 pixel_ray(const mq::OffscreenGlobe& globe, int column, int row) {
    const auto pose = globe.view().camera_pose();
    const Vec3 forward = gm::normalize(pose.forward);
    const Vec3 up = gm::normalize(pose.cam_up);
    const Vec3 right = gm::normalize(cross(forward, up));
    const double tan_half = std::tan(0.5 * globe.view().field_of_view() * DEG);
    const double aspect = static_cast<double>(globe.width()) / globe.height();
    const double x = (column + 0.5) / globe.width() * 2.0 - 1.0;
    const double y = 1.0 - (row + 0.5) / globe.height() * 2.0;
    return gm::normalize(forward + right * (x * tan_half * aspect) + up * (y * tan_half));
}

/// How far a depth buffer's distance may be off at t metres: its step there (float32 depths,
/// a few of their units) and the float32 arithmetic.
double precision(double t, double near_plane) {
    return t * t / near_plane * std::ldexp(1.0, -20) + t * std::ldexp(1.0, -20);
}

float range_at(const mq::OffscreenFrame& frame, int column, int row) {
    return frame.ranges[static_cast<std::size_t>(row) * frame.width + column];
}

QRgb colour_at(const mq::OffscreenFrame& frame, int column, int row) {
    return frame.image().pixel(column, row);
}

} // namespace

TEST_CASE("offscreen: frames at their size, with each pixel's distance from the eye") {
    // Odd sides: the middle pixel's centre is on the line of sight
    mq::OffscreenGlobe globe(201, 151);
    if (!globe.is_valid()) {
        MESSAGE("no GPU here: " << globe.error());
        return;
    }
    look_down(globe);
    CHECK(globe.settle());
    mq::OffscreenFrame frame = globe.render();
    REQUIRE(frame.width == 201);
    REQUIRE(frame.height == 151);
    REQUIRE(frame.rgba.size() == 201u * 151u * 4u);
    REQUIRE(frame.ranges.size() == 201u * 151u);
    CHECK(frame.image().size() == QSize(201, 151));
    const double near_plane = globe.view().scene().stats.near_plane;
    REQUIRE(near_plane > 0.0);

    // Straight down: the ground's vertex at 0, 0, HEIGHT away; the Gulf of Guinea's blue
    CHECK(std::abs(range_at(frame, 100, 75) - HEIGHT) <= precision(HEIGHT, near_plane));
    const QRgb middle = colour_at(frame, 100, 75);
    CHECK(qBlue(middle) > qRed(middle));
    // Elsewhere the ground's triangles, below the ellipsoid between their vertices: in the
    // coarsest tiles' (180 / 2^MIN_LEVEL degrees, GRID - 1 cells a side) by up to R a^2 / 4
    // in a cell's middle, a its side in radians, seen slantwise
    const double cell = 180.0 / (1 << gt::MIN_LEVEL) / (gt::GRID - 1) * DEG;
    const double sag = gm::WGS84_A * cell * cell / 4.0;
    for (int row = 5; row < 151; row += 20) {
        for (int column = 5; column < 201; column += 20) {
            const Vec3 ray = pixel_ray(globe, column, row);
            const double ellipsoid = gm::ray_ellipsoid(globe.view().camera_pose().eye, ray, 0.0);
            const double range = range_at(frame, column, row);
            CHECK(range - ellipsoid > -precision(ellipsoid, near_plane));
            CHECK(range - ellipsoid < 1.5 * sag);
        }
    }

    SUBCASE("a mesh in front of the ground: the distance to its planes") {
        go::MeshItem mesh;
        mesh.points = {{-2.0, -1.5, 1e5}, {2.0, -1.5, 1e5}, {2.0, 1.5, 1e5}, {-2.0, 1.5, 1e5}};
        mesh.triangles = {{0, 1, 2}, {0, 2, 3}};
        mesh.colours = {"#ffff00"};
        mesh.lit = false;
        mesh.altitude_mode = "ellipsoid";
        globe.view().add_object(mesh, "plate");
        CHECK(globe.settle());
        frame = globe.render();
        const double plate_near = globe.view().scene().stats.near_plane;
        Vec3 corners[4];
        for (int k = 0; k < 4; ++k) {
            const auto& p = mesh.points[static_cast<std::size_t>(k)];
            corners[k] = gm::geodetic_point(p[0], p[1], p[2]);
        }
        const Vec3 eye = globe.view().camera_pose().eye;
        int checked = 0;
        for (int row = 0; row < 151; row += 6) {
            for (int column = 0; column < 201; column += 6) {
                const Vec3 ray = pixel_ray(globe, column, row);
                for (const auto& [a, b, c] : {std::array{0, 1, 2}, std::array{0, 2, 3}}) {
                    const Vec3 n = cross(corners[b] - corners[a], corners[c] - corners[a]);
                    const double t = dot(n, corners[a] - eye) / dot(n, ray);
                    const Vec3 p = eye + ray * t;
                    // Well inside the triangle (its barycentric weights)
                    const double area = dot(n, n);
                    const double wa = dot(cross(corners[b] - p, corners[c] - p), n) / area;
                    const double wb = dot(cross(corners[c] - p, corners[a] - p), n) / area;
                    const double wc = 1.0 - wa - wb;
                    if (std::min({wa, wb, wc}) < 0.02) {
                        continue;
                    }
                    CHECK(std::abs(range_at(frame, column, row) - t) <= precision(t, plate_near));
                    const QRgb colour = colour_at(frame, column, row);
                    CHECK(qRed(colour) > 200);
                    CHECK(qGreen(colour) > 200);
                    CHECK(qBlue(colour) < 80);
                    ++checked;
                }
            }
        }
        CHECK(checked > 100);
    }
    SUBCASE("points and lines are not in it") {
        go::PointSetItem point;
        point.points = {{0.0, 0.0, 0.0}};
        point.size = 30.0;
        point.colour = "#ff0000";
        globe.view().add_object(point, "dot");
        CHECK(globe.settle()); // the symbol's image drawn
        frame = globe.render();
        const QRgb colour = colour_at(frame, 100, 75);
        CHECK(qRed(colour) > 200);
        CHECK(qBlue(colour) < 80);
        CHECK(std::abs(range_at(frame, 100, 75) - HEIGHT) <= precision(HEIGHT, near_plane));
    }
    SUBCASE("space: infinite") {
        // From far away the corners see past the Earth; looking away, nothing is there
        globe.view().set_camera_pose({4.0e7, 0.0, 0.0}, {-1.0, 0.0, 0.0}, {0.0, 0.0, 1.0});
        frame = globe.render();
        CHECK(std::isinf(range_at(frame, 0, 0)));
        CHECK(std::isinf(range_at(frame, 200, 150)));
        CHECK(range_at(frame, 100, 75) == doctest::Approx(4.0e7 - gm::WGS84_A).epsilon(1e-5));
        globe.view().set_camera_pose({4.0e7, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 0.0, 1.0});
        frame = globe.render();
        for (const float range : frame.ranges) {
            CHECK(std::isinf(range));
            if (!std::isinf(range)) {
                break;
            }
        }
    }
    SUBCASE("without ranges, and another size") {
        frame = globe.render(false);
        CHECK(frame.ranges.empty());
        CHECK(frame.rgba.size() == 201u * 151u * 4u);
        CHECK(globe.view().scene().range_image_target() == 0);
        globe.set_size(120, 80, 2.0);
        CHECK(globe.view().scene().camera.view_width == 60.0);
        CHECK(globe.view().scene().camera.pixel_ratio == 2.0);
        frame = globe.render();
        CHECK(frame.width == 120);
        CHECK(frame.height == 80);
        CHECK(frame.ranges.size() == 120u * 80u);
        CHECK(frame.image().size() == QSize(120, 80));
    }
    SUBCASE("sizes refused") {
        CHECK_THROWS_AS(globe.set_size(0, 10), std::invalid_argument);
        CHECK_THROWS_AS(globe.set_size(10, 10, 0.0), std::invalid_argument);
        CHECK_THROWS_AS(globe.set_size(10, 10, std::numeric_limits<double>::quiet_NaN()),
                        std::invalid_argument);
        CHECK_THROWS_AS(globe.set_size(1 << 20, 10), std::invalid_argument);
        CHECK(globe.width() == 201);
    }
}
