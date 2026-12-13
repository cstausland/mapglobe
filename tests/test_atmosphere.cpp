// The atmosphere's tables: the
// transmittance against the optical depth worked out by hand, the colours the air gives the
// sky and the sun, a taller air, the haze's march to the ground, the texture's layout, and
// the scene that asks for the tables and puts them on the device in the lit look only. The
// shaders' march against this one is in the Qt tests.

#include <mapglobe/core/globe_atmosphere.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_scene.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace ga = mapglobe::globe_atmosphere;
namespace gd = mapglobe::globe_device;
namespace gs = mapglobe::globe_scene;
using mapglobe::Vec3;

namespace {

const ga::Atmosphere AIR;
const double BOTTOM = AIR.bottom_radius;
const double TOP = AIR.top_radius;

/// A Host that keeps what it is given to do until run() (as one with a worker would).
class QueueHost : public gd::Host {
public:
    std::vector<std::function<void()>> queued;
    int redraws = 0;
    void request_redraw() override { redraws += 1; }
    void post(std::function<void()> task) override { queued.push_back(std::move(task)); }
    void run() {
        std::vector<std::function<void()>> now;
        now.swap(queued);
        for (auto& task : now) {
            task();
        }
    }
};

double relative(double a, double b) {
    return std::abs(a - b) / std::max(std::abs(b), 1e-30);
}

Vec3 unit(Vec3 v) {
    return v / norm(v);
}

} // namespace

TEST_CASE("the air's transmittance: by hand, by finer steps, and in the table") {
    // Straight up from the sea, the optical depth has a closed form: each exponential layer
    // gives its scale height (cut at the top of the air), the ozone's tent its half width.
    // The table's steps.
    const ga::Rgb up = ga::transmittance_to_top(AIR, BOTTOM, 1.0, ga::Steps{}.transmittance);
    for (int c = 0; c < 3; ++c) {
        const double depth =
            AIR.rayleigh_scattering[c] * AIR.rayleigh_scale_height *
                (1.0 - std::exp(-(TOP - BOTTOM) / AIR.rayleigh_scale_height)) +
            AIR.mie_extinction * AIR.mie_scale_height *
                (1.0 - std::exp(-(TOP - BOTTOM) / AIR.mie_scale_height)) +
            AIR.ozone_absorption[c] * AIR.ozone_half_width;
        CAPTURE(c);
        CHECK(relative(up[c], std::exp(-depth)) < 2e-4);
    }
    // Straight up the sky is clear: red keeps 94 %, blue 76 %
    CHECK(up[0] == doctest::Approx(0.940).epsilon(0.002));
    CHECK(up[2] == doctest::Approx(0.762).epsilon(0.002));

    const std::shared_ptr<const ga::Tables> tables = ga::earth_tables();
    // The table's top left texel is that ray
    for (int c = 0; c < 3; ++c) {
        CHECK(relative(tables->pixel(0, 0)[c], up[c]) < 1e-6);
    }
    // Between texels, against far finer steps: within a percent, near the horizon too
    const double cases[][2] = {{BOTTOM + 1000.0, 0.3},   {BOTTOM + 5000.0, 0.02},
                               {BOTTOM + 300.0, -0.005}, {BOTTOM + 30000.0, -0.05},
                               {BOTTOM + 70000.0, 0.7},  {BOTTOM + 12.0, 0.001}};
    for (const auto& [r, mu] : cases) {
        const ga::Rgb fine = ga::transmittance_to_top(AIR, r, mu, 20000);
        const ga::Rgb table = tables->transmittance(r, mu);
        for (int c = 0; c < 3; ++c) {
            CAPTURE(r - BOTTOM);
            CAPTURE(mu);
            CAPTURE(c);
            CHECK(std::abs(table[c] - fine[c]) < 0.01 * fine[c] + 2e-4);
        }
    }
    // At sunset the sun's light is red: blue is nearly all scattered away
    const ga::Rgb sunset = tables->sun_transmittance(BOTTOM, 0.0);
    CHECK(sunset[0] > sunset[1]);
    CHECK(sunset[1] > sunset[2]);
    CHECK(sunset[2] < 0.01);
    CHECK(sunset[0] > 0.02);
    // The sun's disc behind the horizon: a soft edge, then nothing
    const double horizon = -std::sqrt(1.0 - (BOTTOM / (BOTTOM + 2000.0)) * (BOTTOM / (BOTTOM + 2000.0)));
    CHECK(tables->sun_transmittance(BOTTOM + 2000.0, horizon - 0.01)[0] == 0.0);
    CHECK(tables->sun_transmittance(BOTTOM + 2000.0, horizon + 0.01)[0] > 0.0);
}

TEST_CASE("the air's tables: where a ray lies in them, and back") {
    const double cases[][2] = {{BOTTOM, 1.0},           {BOTTOM, 0.0},           {BOTTOM + 500.0, 0.1},
                               {BOTTOM + 20000.0, -0.07}, {BOTTOM + 99000.0, 0.5}, {TOP, -0.15}};
    for (const auto& [r, mu] : cases) {
        const ga::TableXy xy = ga::transmittance_xy(AIR, r, mu);
        CHECK(xy.x >= 0.0);
        CHECK(xy.x <= 1.0);
        const auto [r2, mu2] = ga::transmittance_r_mu(AIR, xy);
        CAPTURE(r - BOTTOM);
        CAPTURE(mu);
        CHECK(r2 == doctest::Approx(r).epsilon(1e-12));
        CHECK(mu2 == doctest::Approx(mu).epsilon(1e-6));
        const auto [r3, mu_s] = ga::sun_r_mu(AIR, ga::sun_xy(AIR, r, mu));
        CHECK(r3 == doctest::Approx(r).epsilon(1e-12));
        CHECK(mu_s == doctest::Approx(mu).epsilon(1e-12));
    }
    // The ground's horizon is the transmittance table's right edge; above it, the left
    CHECK(ga::transmittance_xy(AIR, BOTTOM + 1000.0, 1.0).x == 0.0);
    const double horizon = -std::sqrt(1.0 - (BOTTOM / (BOTTOM + 1000.0)) * (BOTTOM / (BOTTOM + 1000.0)));
    CHECK(ga::transmittance_xy(AIR, BOTTOM + 1000.0, horizon).x == doctest::Approx(1.0));
    CHECK(ga::transmittance_xy(AIR, BOTTOM, 0.3).y == 0.0);
    CHECK(ga::transmittance_xy(AIR, TOP, 0.3).y == 1.0);
}

TEST_CASE("the air's tables: the light scattered more than once, and the sky's on the ground") {
    const std::shared_ptr<const ga::Tables> tables = ga::earth_tables();
    // With the sun high: blue the most, and far less than the sun's own light
    const ga::Rgb noon = tables->multiple_scattering(BOTTOM, 1.0);
    CHECK(noon[2] > noon[1]);
    CHECK(noon[1] > noon[0]);
    CHECK(noon[0] > 0.0);
    CHECK(noon[2] < 0.2);
    // With the sun far below the horizon there is none
    CHECK(tables->multiple_scattering(BOTTOM, -0.8)[2] < 1e-6);

    // The sky's light on level ground at noon: blue, about a tenth of the sun's
    const ga::Rgb sky = tables->irradiance(BOTTOM, 1.0);
    CHECK(sky[2] > sky[1]);
    CHECK(sky[1] > sky[0]);
    CHECK(sky[2] > 0.05);
    CHECK(sky[2] < 0.4);
    CHECK(sky[0] > 0.01);
    // Less as the sun sinks; some still in the twilight; none in the night
    const ga::Rgb evening = tables->irradiance(BOTTOM, 0.2);
    const ga::Rgb twilight = tables->irradiance(BOTTOM, -0.05);
    CHECK(evening[2] < sky[2]);
    CHECK(twilight[2] < evening[2]);
    CHECK(twilight[2] > 1e-4);
    CHECK(tables->irradiance(BOTTOM, -0.5)[2] < 1e-6);
    // At the top of the air there is no sky above
    CHECK(tables->irradiance(TOP, 1.0)[2] < 1e-3 * sky[2]);
}

TEST_CASE("the march through the air: a blue sky, a red sunset, the rim seen from space") {
    const std::shared_ptr<const ga::Tables> tables = ga::earth_tables();
    const Vec3 ground = {0.0, 0.0, BOTTOM + 10.0};
    const Vec3 zenith = {0.0, 0.0, 1.0};

    // Noon: the zenith is blue
    const ga::Scattered noon = ga::march(*tables, ground, zenith, zenith, 32);
    CHECK(noon.light[2] > noon.light[1]);
    CHECK(noon.light[1] > noon.light[0]);
    CHECK(noon.transmittance[2] == doctest::Approx(0.762).epsilon(0.01)); // as the table's
    // The sun on the horizon: looking at it, red over blue far more than at noon
    const Vec3 setting_sun = unit({1.0, 0.0, 0.01});
    const ga::Scattered at_sunset = ga::march(*tables, ground, unit({1.0, 0.0, 0.03}), setting_sun, 32);
    CHECK(at_sunset.light[0] / at_sunset.light[2] > 3.0 * noon.light[0] / noon.light[2]);
    // Across the sky from it the sky is darker than towards it
    const ga::Scattered away = ga::march(*tables, ground, unit({-1.0, 0.0, 0.03}), setting_sun, 32);
    CHECK(away.light[0] < at_sunset.light[0]);
    // Deep in the night: nothing
    const ga::Scattered night = ga::march(*tables, ground, zenith, -zenith, 32);
    CHECK(night.light[2] < 1e-7);

    // From space, 1000 km up: past the air, nothing at all; through the rim on the day
    // side, light; at the ground straight below, haze in front of it
    const Vec3 space = {BOTTOM + 1.0e6, 0.0, 0.0};
    const Vec3 sun = {1.0, 0.0, 0.0};
    const ga::Scattered past = ga::march(*tables, space, unit({-0.3, 0.0, 1.0}), sun, 32);
    CHECK(past.light[2] == 0.0);
    CHECK(past.transmittance[2] == 1.0);
    // Tangent to the sphere 20 km above the sea
    const double tangent = BOTTOM + 20000.0;
    const double r = norm(space);
    const Vec3 rim = unit({-std::sqrt(1.0 - (tangent / r) * (tangent / r)), 0.0, tangent / r});
    const ga::Scattered limb = ga::march(*tables, space, rim, sun, 32);
    CHECK(limb.light[2] > 0.01);
    const ga::Scattered down = ga::march(*tables, space, {-1.0, 0.0, 0.0}, sun, 32);
    CHECK(down.light[2] > 0.0);
    CHECK(down.transmittance[2] == doctest::Approx(0.762).epsilon(0.01));
    // Cut at a distance: 10 km along the ground keeps more of the light behind
    const Vec3 level = {1.0, 0.0, 0.0};
    const ga::Scattered near = ga::march(*tables, ground, level, zenith, 16, 10000.0);
    const ga::Scattered all = ga::march(*tables, ground, level, zenith, 32);
    CHECK(near.transmittance[2] > all.transmittance[2]);
    CHECK(near.transmittance[2] < 1.0);
    CHECK(near.light[2] < all.light[2]);
}

TEST_CASE("the march through a taller air, and the sun's disc at the horizon") {
    const std::shared_ptr<const ga::Tables> tables = ga::earth_tables();
    // Straight up from the sea with the sun overhead: twice as tall, the same light and
    // the same colours (the steps fall at the same heights over two)
    const Vec3 ground = {0.0, 0.0, BOTTOM};
    const Vec3 zenith = {0.0, 0.0, 1.0};
    const ga::Scattered real = ga::march(*tables, ground, zenith, zenith, 24);
    const ga::Scattered taller = ga::march(*tables, ground, zenith, zenith, 24, 1e30, 2.0);
    for (int c = 0; c < 3; ++c) {
        CHECK(relative(taller.light[c], real.light[c]) < 1e-9);
        CHECK(relative(taller.transmittance[c], real.transmittance[c]) < 1e-9);
    }
    // Half way up the taller air is the real air half way up
    const ga::Scattered from_middle =
        ga::march(*tables, {0.0, 0.0, BOTTOM + 20000.0}, zenith, zenith, 24, 1e30, 2.0);
    const ga::Scattered real_middle =
        ga::march(*tables, {0.0, 0.0, BOTTOM + 10000.0}, zenith, zenith, 24);
    CHECK(relative(from_middle.light[2], real_middle.light[2]) < 1e-9);
    // Seen from space, a ray that passes 150 km above the sea misses the real air and
    // crosses the taller one
    const Vec3 space = {BOTTOM + 1.0e6, 0.0, 0.0};
    const double tangent = BOTTOM + 150000.0;
    const double r = norm(space);
    const Vec3 rim = unit({-std::sqrt(1.0 - (tangent / r) * (tangent / r)), 0.0, tangent / r});
    const Vec3 sun = {1.0, 0.0, 0.0};
    CHECK(ga::march(*tables, space, rim, sun, 32).light[2] == 0.0);
    CHECK(ga::march(*tables, space, rim, sun, 32, 1e30, 2.0).light[2] > 0.0);

    // The sun's disc: half of it above the horizon at the sea, all of it a disc higher,
    // none a disc lower; 100 km up the horizon is 10 degrees down
    CHECK(ga::sun_seen(AIR, BOTTOM, 0.0) == doctest::Approx(0.5));
    CHECK(ga::sun_seen(AIR, BOTTOM, ga::SUN_ANGULAR_RADIUS) == 1.0);
    CHECK(ga::sun_seen(AIR, BOTTOM, -ga::SUN_ANGULAR_RADIUS) == 0.0);
    CHECK(ga::sun_seen(AIR, BOTTOM - 100.0, 0.0) == doctest::Approx(0.5)); // below the sea
    CHECK(ga::sun_seen(AIR, TOP, -0.15) == 1.0);
    CHECK(ga::sun_seen(AIR, TOP, -0.2) == 0.0);
    // As the tables' sun_transmittance has it
    const ga::Rgb t = tables->sun_transmittance(BOTTOM + 3000.0, 0.001);
    const ga::Rgb whole = tables->transmittance(BOTTOM + 3000.0, 0.001);
    CHECK(t[0] == doctest::Approx(whole[0] * ga::sun_seen(AIR, BOTTOM + 3000.0, 0.001)));
}

TEST_CASE("the march to the ground: the haze's 12 steps against many, near and from space") {
    const std::shared_ptr<const ga::Tables> tables = ga::earth_tables();
    const Vec3 sun_high = unit({1.0, 0.0, 1.0});
    const Vec3 sun_low = unit({0.0, 1.0, 0.05});
    // A point on the sea at an angle from the eye's nadir (the z axis)
    auto ground_at = [](double angle) {
        return Vec3{std::sin(angle), 0.0, std::cos(angle)} * BOTTOM;
    };
    struct Case {
        double height;
        double angle;
        Vec3 sun;
    };
    const Case cases[] = {
        {300.0, 30000.0 / BOTTOM, sun_high}, // from a hill, over 30 km
        {300.0, 30000.0 / BOTTOM, sun_low},
        {4000.0, 100000.0 / BOTTOM, sun_high}, // from a mountain, to the horizon
        {4000.0, 3000.0 / BOTTOM, sun_high},
        {99000.0, 0.0, sun_high},  // straight down, from inside the air's top
        {101000.0, 0.0, sun_high}, // and from just above it
        {1.2e7, 0.0, sun_high},    // from space: the disc's middle
        {1.2e7, 1.2, sun_high},    // and near its edge
        {5.0e5, 0.35, sun_high},   // from orbit, far ground
    };
    for (const Case& c : cases) {
        CAPTURE(c.height);
        CAPTURE(c.angle);
        const Vec3 eye = {0.0, 0.0, BOTTOM + c.height};
        const Vec3 to = ground_at(c.angle) - eye;
        const double reach = norm(to);
        const ga::Scattered fine = ga::march(*tables, eye, to / reach, c.sun, 400, reach);
        const ga::Scattered haze = ga::march(*tables, eye, to / reach, c.sun, 12, reach);
        for (int k = 0; k < 3; ++k) {
            CHECK(relative(haze.light[k], fine.light[k]) < 0.015);
            CHECK(std::abs(haze.transmittance[k] - fine.transmittance[k]) < 0.01);
        }
    }
    // As the eye leaves the air, looking down, the light changes smoothly
    auto down = [&](double height) {
        const Vec3 eye = {0.0, 0.0, BOTTOM + height};
        return ga::march(*tables, eye, {0.0, 0.0, -1.0}, sun_high, 12, height);
    };
    const ga::Scattered below = down(TOP - BOTTOM - 10.0);
    const ga::Scattered above = down(TOP - BOTTOM + 10.0);
    CHECK(relative(below.light[2], above.light[2]) < 1e-3);
}

TEST_CASE("the air's tables in one texture") {
    const auto start = std::chrono::steady_clock::now();
    const ga::Tables tables = ga::compute_tables(AIR);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    MESSAGE("the tables took " << seconds * 1000.0 << " ms");
    REQUIRE(tables.rgba.size() == static_cast<std::size_t>(ga::TABLES_WIDTH * ga::TABLES_HEIGHT * 4));
    // In the three tables: values from 0, alpha 1; around them, nothing (alpha 0)
    auto in_table = [](int x, int y) {
        return y < ga::TRANSMITTANCE_HEIGHT ||
               (x >= ga::SCATTERING_X && x < ga::SCATTERING_X + ga::SCATTERING_SIZE &&
                y >= ga::SCATTERING_Y && y < ga::SCATTERING_Y + ga::SCATTERING_SIZE) ||
               (x >= ga::IRRADIANCE_X && x < ga::IRRADIANCE_X + ga::IRRADIANCE_WIDTH &&
                y >= ga::IRRADIANCE_Y && y < ga::IRRADIANCE_Y + ga::IRRADIANCE_HEIGHT);
    };
    int wrong = 0;
    for (int y = 0; y < ga::TABLES_HEIGHT; ++y) {
        for (int x = 0; x < ga::TABLES_WIDTH; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * ga::TABLES_WIDTH + x) * 4;
            const bool table = in_table(x, y);
            for (int c = 0; c < 3; ++c) {
                const float v = tables.rgba[i + c];
                wrong += (!std::isfinite(v) || v < 0.0f || (!table && v != 0.0f)) ? 1 : 0;
            }
            wrong += tables.rgba[i + 3] != (table ? 1.0f : 0.0f) ? 1 : 0;
        }
    }
    CHECK(wrong == 0);
    // The same as the kept ones, which are made once
    CHECK(tables.rgba == ga::earth_tables()->rgba);
    CHECK(ga::earth_tables() == ga::earth_tables());
    // Each table where the header says: a texel centre reads its own pixel
    const ga::Rgb t = tables.transmittance(BOTTOM, 1.0);
    CHECK(t == tables.pixel(0, 0));
    const auto [r_ms, mu_ms] = ga::sun_r_mu(AIR, {5.0 / 31.0, 7.0 / 31.0});
    CHECK(tables.multiple_scattering(r_ms, mu_ms)[2] ==
          doctest::Approx(tables.pixel(ga::SCATTERING_X + 5, ga::SCATTERING_Y + 7)[2]));
    const auto [r_e, mu_e] = ga::sun_r_mu(AIR, {40.0 / 63.0, 3.0 / 15.0});
    CHECK(tables.irradiance(r_e, mu_e)[2] ==
          doctest::Approx(tables.pixel(ga::IRRADIANCE_X + 40, ga::IRRADIANCE_Y + 3)[2]));
}

TEST_CASE("the air's tables: as computed, against far finer ones") {
    ga::Steps fine;
    fine.transmittance = 400;
    fine.scattering = 32;
    fine.scattering_zeniths = 48;
    fine.scattering_azimuths = 4;
    fine.irradiance = 32;
    fine.irradiance_zeniths = 16;
    fine.irradiance_azimuths = 8;
    const std::shared_ptr<const ga::Tables> tables = ga::earth_tables();
    const ga::Tables finer = ga::compute_tables(AIR, fine);
    // The largest and the mean difference over a table's texels, relative to the finer
    // value, where there is light to speak of (over a thousandth of the table's most)
    struct Difference {
        double largest = 0.0;
        double mean = 0.0;
    };
    auto difference = [&](int left, int top, int width, int height) {
        double most = 0.0;
        for (int y = top; y < top + height; ++y) {
            for (int x = left; x < left + width; ++x) {
                for (int c = 0; c < 3; ++c) {
                    most = std::max(most, finer.pixel(x, y)[c]);
                }
            }
        }
        Difference d;
        int count = 0;
        for (int y = top; y < top + height; ++y) {
            for (int x = left; x < left + width; ++x) {
                for (int c = 0; c < 3; ++c) {
                    const double b = finer.pixel(x, y)[c];
                    if (b > 1e-3 * most) {
                        const double e = relative(tables->pixel(x, y)[c], b);
                        d.largest = std::max(d.largest, e);
                        d.mean += e;
                        count += 1;
                    }
                }
            }
        }
        d.mean /= std::max(count, 1);
        return d;
    };
    const Difference t = difference(0, 0, ga::TRANSMITTANCE_WIDTH, ga::TRANSMITTANCE_HEIGHT);
    const Difference m = difference(ga::SCATTERING_X, ga::SCATTERING_Y, ga::SCATTERING_SIZE,
                                    ga::SCATTERING_SIZE);
    // Its rows below 85 km: above them there is next to no air, and a twilight on the
    // horizon's edge that the directions only roughly catch
    const Difference m_low = difference(ga::SCATTERING_X, ga::SCATTERING_Y, ga::SCATTERING_SIZE,
                                        ga::SCATTERING_SIZE - 3);
    const Difference e = difference(ga::IRRADIANCE_X, ga::IRRADIANCE_Y, ga::IRRADIANCE_WIDTH,
                                    ga::IRRADIANCE_HEIGHT);
    MESSAGE("transmittance: largest " << t.largest << ", mean " << t.mean);
    MESSAGE("multiple scattering: largest " << m.largest << " (below 85 km " << m_low.largest
                                            << "), mean " << m.mean);
    MESSAGE("irradiance: largest " << e.largest << ", mean " << e.mean);
    CHECK(t.largest < 0.01);
    CHECK(t.mean < 1e-3);
    CHECK(m_low.largest < 0.15);
    CHECK(m.mean < 0.01);
    CHECK(e.largest < 0.05);
    CHECK(e.mean < 0.025);
}

TEST_CASE("the scene: the atmosphere's texture in the lit look only, once the tables are here") {
    QueueHost host;
    gd::RecordingDevice device;
    {
        gs::GlobeScene scene(host);
        scene.resize(400, 300, 1.0);
        // The flat look asks for nothing, and its frame block has no air (light.z and
        // atmosphere.z, which atmosphere.glsl reads)
        gd::Frame frame = scene.render(device);
        CHECK(frame.passes.at(0).atmosphere == 0);
        CHECK(device.float_textures.empty());
        CHECK(host.queued.empty());
        CHECK(frame.passes.at(0).frame_uniforms[10] == 0.0f);
        CHECK(frame.passes.at(0).frame_uniforms[58] == 0.0f);

        scene.set_lighting(true);
        frame = scene.render(device);
        CHECK(frame.passes.at(0).atmosphere == 0); // asked for; not here yet
        CHECK(frame.passes.at(0).frame_uniforms[10] == 0.0f);
        CHECK(frame.passes.at(0).frame_uniforms[58] == 1.0f); // the real air
        CHECK(host.queued.size() == 1);
        CHECK(scene.atmosphere_pending()); // the view is busy (a snapshot waits)
        frame = scene.render(device);
        CHECK(host.queued.size() == 1); // asked once
        const int redraws = host.redraws;
        host.run();
        CHECK(host.redraws > redraws);
        CHECK_FALSE(scene.atmosphere_pending());
        frame = scene.render(device);
        const int texture = frame.passes.at(0).atmosphere;
        REQUIRE(texture != 0);
        REQUIRE(device.float_textures.count(texture) == 1);
        CHECK(device.textures.at(texture) == std::pair{ga::TABLES_WIDTH, ga::TABLES_HEIGHT});
        CHECK(device.float_textures.at(texture) == ga::earth_tables()->rgba);
        CHECK(frame.passes.at(0).frame_uniforms[10] == 1.0f);
        scene.set_sky(true, std::nullopt, std::nullopt, 3.0);
        CHECK(scene.render(device).passes.at(0).frame_uniforms[58] == 3.0f);
        // Kept for the flat look too (the shaders do not read it there), and made once
        scene.set_lighting(false);
        CHECK(scene.render(device).passes.at(0).atmosphere == texture);
        scene.set_lighting(true);
        CHECK(scene.render(device).passes.at(0).atmosphere == texture);
        CHECK(device.float_textures.size() == 1);

        // A new device: a new texture, from the tables kept
        scene.gpu_lost();
        gd::RecordingDevice another;
        CHECK(scene.render(another).passes.at(0).atmosphere != 0);
        CHECK(another.float_textures.size() == 1);
        CHECK(host.queued.empty());

        // A device without float textures gets none
        gs::GlobeScene plain(host);
        gd::RecordingDevice no_floats;
        no_floats.caps.float_textures = false;
        plain.set_lighting(true);
        CHECK(plain.render(no_floats).passes.at(0).atmosphere == 0);
        CHECK(host.queued.empty());
    }
    // A scene gone before its tables are done
    {
        QueueHost later;
        {
            gs::GlobeScene scene(later);
            scene.set_lighting(true);
            scene.render(device);
        }
        CHECK(later.queued.size() == 1);
        later.run(); // nothing left to give them to
    }
}
