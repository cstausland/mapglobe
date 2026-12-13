// GlobeScene's stars and time: off by default and then
// every frame is as before; on, one draw just after the sky, placed for the view's time.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_light.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_stars.hpp>

#include <doctest/doctest.h>

#include <limits>
#include <optional>
#include <stdexcept>

namespace gd = mapglobe::globe_device;
namespace gs = mapglobe::globe_scene;
namespace gst = mapglobe::globe_stars;
using mapglobe::Mat3;

namespace {

class ClockHost : public gd::Host {
public:
    double clock = 1.7e9;
    int redraws = 0;
    double wall_time() override { return clock; }
    void request_redraw() override { ++redraws; }
};

gst::Catalogue two_stars() {
    return gst::read_catalogue("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n"
                               "2491,9 Alp CMa,101.28708,-16.71611,-0.553,-1.205,-1.46,0.00\n"
                               "424,1 Alp UMi,37.95292,89.26417,0.038,-0.015,2.02,0.60\n");
}

std::vector<gd::DrawCommand> far_draws(const gd::Frame& frame) {
    return frame.passes.at(0).slices.at(0).draws;
}

const gd::DrawCommand* star_draw(const gd::Frame& frame) {
    const gd::DepthSlice& slice = frame.passes.at(0).slices.at(0);
    for (const gd::DrawCommand& draw : slice.draws) {
        if (draw.pipeline == gd::PIPELINE_STARS) {
            return &draw;
        }
    }
    return nullptr;
}

// The star draw's uniform row (float32), as the device gets it.
std::vector<float> star_uniforms(const gd::Frame& frame) {
    const gd::DepthSlice& slice = frame.passes.at(0).slices.at(0);
    for (std::size_t i = 0; i < slice.draws.size(); ++i) {
        if (slice.draws[i].pipeline == gd::PIPELINE_STARS) {
            const auto first = slice.draw_uniforms.begin() +
                               static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
            return {first, first + gd::DRAW_UNIFORM_FLOATS};
        }
    }
    return {};
}

} // namespace

TEST_CASE("scene: the stars are off by default, and then the frame is as before") {
    ClockHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    scene.set_star_catalogue(two_stars());
    const gd::Frame frame = scene.render(device);
    CHECK_FALSE(scene.stars_on);
    CHECK(star_draw(frame) == nullptr);
    REQUIRE_FALSE(far_draws(frame).empty());
    CHECK(far_draws(frame).front().pipeline == gd::PIPELINE_SKY);
    CHECK(device.buffers.empty() == false); // the surface's, not the stars'
    for (const auto& [handle, buffer] : device.buffers) {
        CHECK(buffer.second.size() != 2 * gd::STAR_INSTANCE_FLOATS * 4);
    }
}

TEST_CASE("scene: the stars, just after the sky, placed for the time") {
    ClockHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 2.0);
    gd::RecordingDevice device;

    // On without a catalogue: nothing to draw.
    scene.set_stars(true, 1.5);
    CHECK(star_draw(scene.render(device)) == nullptr);

    scene.set_star_catalogue(two_stars());
    gd::Frame frame = scene.render(device);
    std::vector<gd::DrawCommand> draws = far_draws(frame);
    REQUIRE(draws.size() >= 2);
    CHECK(draws[0].pipeline == gd::PIPELINE_SKY);
    CHECK(draws[1].pipeline == gd::PIPELINE_STARS);
    CHECK(draws[1].instance_count == 2);
    REQUIRE(device.buffers.count(draws[1].instance_buffer) == 1);
    CHECK(device.buffers.at(draws[1].instance_buffer).second.size() ==
          2 * gd::STAR_INSTANCE_FLOATS * 4);
    CHECK(device.buffers.at(draws[1].vertex_buffer).second.size() == 8 * 4); // the corners

    // The row: to_ecef for the Host's clock, the far slice's projection, the settings.
    std::vector<float> row = star_uniforms(frame);
    Mat3 expected = gst::j2000_to_ecef(host.clock);
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            CHECK(row[static_cast<std::size_t>(c * 4 + r)] ==
                  doctest::Approx(expected.m[r][c]).epsilon(1e-6));
        }
    }
    CHECK(row[15] == 1.0f);
    const gd::DepthSlice& far_slice = frame.passes[0].slices[0];
    CHECK(row[16] == doctest::Approx(far_slice.projection.m[0][0]).epsilon(1e-6));
    CHECK(row[32] == 1.5f);
    CHECK(row[33] == 1.0f); // the sky is on

    // set_time places the stars and the sun; nothing follows the clock again.
    CHECK_FALSE(scene.time().has_value());
    scene.set_time(1.0e9);
    CHECK(scene.time() == 1.0e9);
    CHECK(scene.view_time() == 1.0e9);
    frame = scene.render(device);
    row = star_uniforms(frame);
    expected = gst::j2000_to_ecef(1.0e9);
    CHECK(row[0] == doctest::Approx(expected.m[0][0]).epsilon(1e-6));
    CHECK(row[1] == doctest::Approx(expected.m[1][0]).epsilon(1e-6));
    const mapglobe::Vec3 sun = mapglobe::globe_light::sun_direction_ecef(1.0e9);
    CHECK(frame.passes[0].frame_uniforms[4] == doctest::Approx(sun.x).epsilon(1e-6));
    scene.set_time(-3.0e9); // 1874 is a time too
    CHECK(scene.view_time() == -3.0e9);
    scene.set_time(std::nullopt);
    CHECK(scene.view_time() == host.clock);
    CHECK_THROWS_AS(scene.set_time(std::numeric_limits<double>::infinity()), std::invalid_argument);

    // The sky off: the stars show everywhere, and are the first draw.
    scene.set_sky(false);
    frame = scene.render(device);
    CHECK(far_draws(frame).front().pipeline == gd::PIPELINE_STARS);
    CHECK(star_uniforms(frame)[33] == 0.0f);

    // Brightness: kept when not given; 0 draws nothing; out of range throws.
    scene.set_stars(true);
    CHECK(scene.star_brightness == 1.5);
    scene.set_stars(true, 0.0);
    CHECK(star_draw(scene.render(device)) == nullptr);
    CHECK_THROWS_AS(scene.set_stars(true, -1.0), std::invalid_argument);
    CHECK_THROWS_AS(scene.set_stars(true, 101.0), std::invalid_argument);
    scene.set_stars(false, 1.0);
    CHECK(star_draw(scene.render(device)) == nullptr);

    // A new catalogue: the old buffer goes at the next frame; after a lost GPU, new ones.
    scene.set_stars(true);
    const int old_buffer = star_draw(scene.render(device))->instance_buffer;
    scene.set_star_catalogue(gst::read_catalogue("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n"
                                                 "1,,1,2,0,0,5,\n"));
    frame = scene.render(device);
    CHECK(device.buffers.count(old_buffer) == 0);
    CHECK(star_draw(frame)->instance_count == 1);
    scene.gpu_lost();
    gd::RecordingDevice fresh;
    CHECK(star_draw(scene.render(fresh))->instance_count == 1);
}
