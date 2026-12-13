// The lit look: the sun's place, the sun that follows
// the camera, the settings, and what a lit frame tells the shaders. The flat look's frames
// are the shared cases' (tests/cases), so they stay as they were.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_light.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gl = mapglobe::globe_light;
namespace gm = mapglobe::globe_math;
namespace gs = mapglobe::globe_scene;
namespace gt = mapglobe::globe_tiles;
using mapglobe::Vec3;

namespace {

constexpr double DEGREE = 3.14159265358979323846 / 180.0;

class StillHost : public gd::Host {
public:
    double clock = 1.7e9;
    double wall_time() override { return clock; }
    void request_redraw() override {}
};

/// Seconds since 1970 of a UTC date and time (the proleptic Gregorian calendar).
double utc(int year, int month, int day, int hour, int minute) {
    const int y = month <= 2 ? year - 1 : year;
    const int era = y / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = static_cast<long long>(era) * 146097 + doe - 719468;
    return static_cast<double>(days) * 86400.0 + hour * 3600.0 + minute * 60.0;
}

/// The surface draws' uniform rows of the frame's screen pass (its last: a lit frame's
/// shadow pass comes first), as the device gets them.
std::vector<std::vector<float>> surface_rows(const gd::Frame& frame) {
    std::vector<std::vector<float>> rows;
    for (const gd::DepthSlice& slice : frame.passes.back().slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            if (slice.draws[i].pipeline == gd::PIPELINE_SURFACE) {
                const auto first = slice.draw_uniforms.begin() +
                                   static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
                rows.emplace_back(first, first + gd::DRAW_UNIFORM_FLOATS);
            }
        }
    }
    return rows;
}

Vec3 frame_sun(const gd::Frame& frame) {
    const std::vector<float>& f = frame.passes.back().frame_uniforms;
    return {f[4], f[5], f[6]};
}

double elevation_at(Vec3 sun, Vec3 place) {
    const gm::Geodetic g = gm::point_to_geodetic(place);
    return std::asin(dot(sun, gm::surface_normal(g.lon, g.lat))) / DEGREE;
}

} // namespace

TEST_CASE("the sun: over the tropics at the solstices, the equator at the equinoxes") {
    // 2026's solstices and equinoxes (UTC): the sun's declination is at its extremes, or 0
    CHECK(gl::subsolar_point(utc(2026, 6, 21, 8, 24)).lat == doctest::Approx(23.436).epsilon(0.0005));
    CHECK(gl::subsolar_point(utc(2026, 12, 21, 20, 50)).lat ==
          doctest::Approx(-23.436).epsilon(0.0005));
    CHECK(std::abs(gl::subsolar_point(utc(2026, 3, 20, 14, 46)).lat) < 0.02);
    CHECK(std::abs(gl::subsolar_point(utc(2026, 9, 23, 0, 5)).lat) < 0.02);
    // At noon UTC the sun is west of Greenwich by the equation of time: 16 min 25 s early in
    // early November (west 4.10 degrees), 14 min 14 s late in mid February (east 3.56)
    CHECK(gl::subsolar_point(utc(2026, 11, 3, 12, 0)).lon == doctest::Approx(-4.10).epsilon(0.01));
    CHECK(gl::subsolar_point(utc(2026, 2, 11, 12, 0)).lon == doctest::Approx(3.56).epsilon(0.015));
}

TEST_CASE("the sun following the camera: over the left shoulder, never low") {
    StillHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.camera.lon = 10.0;
    scene.camera.lat = 60.0;
    scene.camera.height = 20000.0;
    gd::RecordingDevice device;
    const Vec3 by_time = gl::sun_direction_ecef(host.clock);
    CHECK(norm(scene.sun_direction() - by_time) == 0.0);

    // Looking straight down: from behind the viewer, up and to the left, 46.7 degrees up
    scene.set_sun_follows_camera(true);
    CHECK(scene.light.sun_follows_camera);
    gd::Frame frame = scene.render(device);
    Vec3 sun = frame_sun(frame);
    CHECK(norm(sun) == doctest::Approx(1.0).epsilon(1e-6));
    const mapglobe::Mat3 view = scene.camera.view_rotation();
    Vec3 in_view = view * sun;
    CHECK(in_view.x < 0.0);
    CHECK(in_view.y > 0.0);
    CHECK(in_view.z > 0.0);
    const Vec3 centre = *scene.camera.centre_ground_point();
    CHECK(elevation_at(sun, centre) == doctest::Approx(46.7).epsilon(0.002));

    // Looking at the horizon, and above it: still at least 30 degrees up where the view's
    // centre is on the ground (or under the camera)
    for (const double tilt : {80.0, 110.0}) {
        scene.camera.tilt = tilt;
        scene.camera.heading = 135.0;
        frame = scene.render(device);
        sun = frame_sun(frame);
        const auto place = scene.camera.centre_ground_point();
        const Vec3 where = place ? *place : gm::geodetic_point(10.0, 60.0, 0.0);
        CHECK(elevation_at(sun, where) >= 30.0 - 1e-6);
        CHECK(norm(sun) == doctest::Approx(1.0).epsilon(1e-6));
    }
    // From space it lights the side in view
    scene.camera.tilt = 0.0;
    scene.camera.height = 2.0e7;
    frame = scene.render(device);
    sun = frame_sun(frame);
    CHECK(dot(sun, gm::normalize(scene.camera.eye())) > 0.7);

    scene.set_sun_follows_camera(false);
    frame = scene.render(device);
    CHECK(norm(frame_sun(frame) - by_time) < 1e-6);
}

TEST_CASE("the lit look: its settings, and what a frame tells the shaders") {
    StillHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;

    // Flat (the default): nothing lights, and the surface rows carry nothing of the light
    CHECK_FALSE(scene.light.lit);
    gd::Frame frame = scene.render(device);
    CHECK(frame.passes[0].frame_uniforms[8] == 0.0f);
    CHECK(frame.passes[0].frame_uniforms[9] == 0.35f);
    std::vector<std::vector<float>> rows = surface_rows(frame);
    REQUIRE_FALSE(rows.empty());
    for (const std::vector<float>& row : rows) {
        for (int k = 48; k < 52; ++k) {
            CHECK(row[static_cast<std::size_t>(k)] == 0.0f);
        }
    }

    // Lit: each surface draw has its tile's centre and its layer's shading (the fill's: 1)
    scene.set_lighting(true);
    scene.set_night_brightness(0.2);
    frame = scene.render(device);
    CHECK(frame.passes.back().frame_uniforms[8] == 1.0f);
    CHECK(frame.passes.back().frame_uniforms[9] == 0.2f);
    rows = surface_rows(frame);
    REQUIRE_FALSE(rows.empty());
    for (const std::vector<float>& row : rows) {
        const Vec3 centre = {row[48], row[49], row[50]};
        CHECK(norm(centre) > 6.0e6);
        CHECK(norm(centre) < 6.4e6);
        CHECK(row[51] == 1.0f);
    }

    CHECK_THROWS_AS(scene.set_night_brightness(-0.1), std::invalid_argument);
    CHECK_THROWS_AS(scene.set_night_brightness(1.5), std::invalid_argument);
    CHECK(scene.light.night_brightness == 0.2);

    // A layer's shading: how strongly the relief shades it, 0 to 1
    const std::vector<gt::TileSet> sets = gt::parse_tile_sets(R"({"plain": {
        "projection": "EPSG:4326", "top_left": [-180.0, 90.0], "resolution_z0": 0.703125,
        "matrix_size_z0": [2, 1], "tile_size": 256, "min_zoom": 0, "max_zoom": 5,
        "folder": "plain", "extension": "png"}})");
    scene.set_layers({std::make_shared<gt::ImageryLayer>("plain", sets.at(0), "tiles")});
    CHECK(scene.surface.layer("plain")->shading == 1.0);
    scene.set_layer_shading("plain", 0.25);
    CHECK(scene.surface.layer("plain")->shading == 0.25);
    CHECK_THROWS_AS(scene.set_layer_shading("plain", 1.01), std::invalid_argument);
    CHECK(scene.surface.layer("plain")->shading == 0.25);
    scene.set_layer_shading("no such layer", 0.5); // nothing to shade
}
