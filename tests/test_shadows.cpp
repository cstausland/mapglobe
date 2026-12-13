// The sun's shadows: the cascades' plan, the
// Shadow block the shaders get, where a point falls in the map as the shadow pass draws it,
// and the scene's shadow pass. The pictures are the Qt tests' (test_rhi_device.cpp).

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_shadows.hpp>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

namespace gc = mapglobe::globe_camera;
namespace gd = mapglobe::globe_device;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gsh = mapglobe::globe_shadows;
using mapglobe::Mat4;
using mapglobe::Vec3;

namespace {

class StillHost : public gd::Host {
public:
    double clock = 1.7e9;
    double wall_time() override { return clock; }
    void request_redraw() override {}
};

gc::GlobeCamera low_camera() {
    gc::GlobeCamera camera;
    camera.lon = 10.0;
    camera.lat = 60.0;
    camera.height = 500.0;
    camera.heading = 30.0;
    camera.tilt = 70.0;
    return camera;
}

/// The sun 30 degrees up in the south-west of the camera's place.
Vec3 afternoon_sun(const gc::GlobeCamera& camera) {
    const Vec3 up = gm::surface_normal(camera.lon, camera.lat);
    const Vec3 east = gm::normalize(cross({0.0, 0.0, 1.0}, up));
    const Vec3 north = cross(up, east);
    const double level = std::cos(30.0 * std::acos(-1.0) / 180.0);
    return gm::normalize(up * 0.5 + (east * -1.0 + north * -1.0) * (level / std::sqrt(2.0)));
}

/// A row's matrix at `at` (column-major, as the device gets it) times (v, 1).
std::array<double, 4> apply(const gd::Row& row, int at, const std::array<double, 4>& v) {
    std::array<double, 4> out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[static_cast<std::size_t>(r)] +=
                static_cast<double>(row[static_cast<std::size_t>(at + c * 4 + r)]) *
                v[static_cast<std::size_t>(c)];
        }
    }
    return out;
}

/// The draw's row in a slice.
gd::Row row_of(const gd::DepthSlice& slice, std::size_t i) {
    gd::Row row{};
    for (std::size_t k = 0; k < row.size(); ++k) {
        row[k] = slice.draw_uniforms[i * gd::DRAW_UNIFORM_FLOATS + k];
    }
    return row;
}

/// Where clip space lands in the map (0 to 1 from its bottom left), and its depth.
std::array<double, 3> in_map(const std::array<double, 4>& clip,
                             const std::array<double, 4>& viewport) {
    const double x = clip[0] / clip[3];
    const double y = clip[1] / clip[3];
    const double z = clip[2] / clip[3];
    return {(viewport[0] + (0.5 + 0.5 * x) * viewport[2]) / gsh::MAP_SIZE,
            (viewport[1] + (0.5 + 0.5 * y) * viewport[3]) / gsh::MAP_SIZE, 0.5 + 0.5 * z};
}

int count_pipeline(const gd::RenderPass& pass, int pipeline) {
    int n = 0;
    for (const gd::DepthSlice& slice : pass.slices) {
        for (const gd::DrawCommand& d : slice.draws) {
            n += d.pipeline == pipeline ? 1 : 0;
        }
    }
    return n;
}

} // namespace

TEST_CASE("shadows: the automatic distance, and how far towards the sun casters stand") {
    CHECK(gsh::auto_distance(10.0) == gsh::MIN_DISTANCE);
    CHECK(gsh::auto_distance(1000.0) == 40000.0);
    CHECK(gsh::auto_distance(1.0e6) == gsh::MAX_DISTANCE);
    CHECK(gsh::caster_reach(1000.0, 0.5) == doctest::Approx(2000.0));
    CHECK(gsh::caster_reach(1000.0, 0.0) == doctest::Approx(50000.0)); // the lowest sun's
    CHECK(gsh::caster_reach(1000.0, -0.3) == doctest::Approx(50000.0));
    CHECK(gsh::caster_reach(9000.0, 0.01) == gsh::MAX_REACH);
    CHECK(gsh::caster_reach(-5.0, 0.5) == 0.0);
}

TEST_CASE("shadows: cascades over the view's depths, steady as the eye moves and turns") {
    const gc::GlobeCamera camera = low_camera();
    const Vec3 sun = afternoon_sun(camera);
    const double reach = 3000.0;

    // The light's axes: z towards the sun, x level with the equator's plane
    gsh::Plan plan = gsh::plan_cascades(camera, sun, 1.0, 20000.0, reach);
    const Vec3 x = {plan.light.m[0][0], plan.light.m[0][1], plan.light.m[0][2]};
    const Vec3 y = {plan.light.m[1][0], plan.light.m[1][1], plan.light.m[1][2]};
    const Vec3 z = {plan.light.m[2][0], plan.light.m[2][1], plan.light.m[2][2]};
    CHECK(norm(z - sun) < 1e-12);
    CHECK(std::abs(x.z) < 1e-12);
    CHECK(norm(x) == doctest::Approx(1.0));
    CHECK(norm(y) == doctest::Approx(1.0));
    CHECK(std::abs(dot(x, y)) < 1e-12);
    CHECK(norm(cross(x, y) - z) < 1e-12);

    // How many: a factor of 8 in depth each, at most four
    CHECK(plan.cascades.size() == 4);
    CHECK(gsh::plan_cascades(camera, sun, 100.0, 500.0, reach).cascades.size() == 1);
    CHECK(gsh::plan_cascades(camera, sun, 100.0, 5000.0, reach).cascades.size() == 2);
    CHECK(gsh::plan_cascades(camera, sun, 100.0, 100.0, reach).cascades.empty());
    CHECK(gsh::plan_cascades(camera, sun, 0.0, 5000.0, reach).cascades.empty());

    // From the near plane to the distance, end to end; each in its quarter of the map
    CHECK(plan.distance == 20000.0);
    CHECK(plan.cascades.front().near_depth == doctest::Approx(1.0));
    CHECK(plan.cascades.back().far_depth == 20000.0);
    const gc::Axes axes = camera.axes();
    const Vec3 eye = camera.eye();
    const Vec3 eye_light = plan.light * eye;
    const double th = camera.tan_half_fov();
    for (std::size_t i = 0; i < plan.cascades.size(); ++i) {
        const gsh::Cascade& c = plan.cascades[i];
        CAPTURE(i);
        CHECK(c.far_depth > c.near_depth);
        if (i > 0) {
            CHECK(c.near_depth == plan.cascades[i - 1].far_depth);
        }
        CHECK(c.viewport[0] == static_cast<double>((i % 2) * gsh::CASCADE_SIZE));
        CHECK(c.viewport[1] == static_cast<double>((i / 2) * gsh::CASCADE_SIZE));
        CHECK(c.viewport[2] == gsh::CASCADE_SIZE);
        CHECK(c.viewport[3] == gsh::CASCADE_SIZE);
        // Its size an eighth of an octave's step; its centre on whole texels of light space
        const double steps = 8.0 * std::log2(c.half_size);
        CHECK(std::abs(steps - std::round(steps)) < 1e-9);
        const double tx = (eye_light.x + c.centre_x) / c.texel();
        const double ty = (eye_light.y + c.centre_y) / c.texel();
        CHECK(std::abs(tx - std::round(tx)) < 1e-6);
        CHECK(std::abs(ty - std::round(ty)) < 1e-6);
        // Its box holds the stretch of the view, with room above for casters
        CHECK(c.z_top - c.z_bottom >= 2.0 * c.half_size + reach - 1e-6);
        for (const double depth : {c.near_depth, c.far_depth}) {
            for (const double sx : {-1.0, 1.0}) {
                for (const double sy : {-1.0, 1.0}) {
                    const Vec3 corner = (axes.forward + axes.right * (sx * th * camera.aspect()) +
                                         axes.cam_up * (sy * th)) *
                                        depth;
                    const Vec3 q = plan.light * corner;
                    CHECK(std::abs(q.x - c.centre_x) <= c.half_size + c.texel());
                    CHECK(std::abs(q.y - c.centre_y) <= c.half_size + c.texel());
                    CHECK(q.z >= c.z_bottom - 1e-6);
                    CHECK(q.z <= c.z_top - reach + 1e-6);
                }
            }
        }
        // The projection: the square to -1..1, depth 0 at the top to 1 at the bottom
        const Mat4& p = c.projection;
        CHECK(p.m[0][0] * c.centre_x + p.m[0][3] == doctest::Approx(0.0));
        CHECK(p.m[1][1] * (c.centre_y + c.half_size) + p.m[1][3] == doctest::Approx(1.0));
        CHECK(p.m[2][2] * c.z_top + p.m[2][3] == doctest::Approx(-1.0));
        CHECK(p.m[2][2] * c.z_bottom + p.m[2][3] == doctest::Approx(1.0));
    }

    // A step of the eye: the squares keep their sizes, and their texels stay on the ground
    gc::GlobeCamera moved = camera;
    moved.lon += 3.7e-5; // some 2 m
    moved.lat -= 1.1e-5;
    const gsh::Plan after = gsh::plan_cascades(moved, sun, 1.0, 20000.0, reach);
    const Vec3 moved_light = after.light * moved.eye();
    REQUIRE(after.cascades.size() == plan.cascades.size());
    for (std::size_t i = 0; i < plan.cascades.size(); ++i) {
        const gsh::Cascade& a = plan.cascades[i];
        const gsh::Cascade& b = after.cascades[i];
        CHECK(b.half_size == a.half_size);
        const double dx = ((moved_light.x + b.centre_x) - (eye_light.x + a.centre_x)) / a.texel();
        const double dy = ((moved_light.y + b.centre_y) - (eye_light.y + a.centre_y)) / a.texel();
        CHECK(std::abs(dx - std::round(dx)) < 1e-6);
        CHECK(std::abs(dy - std::round(dy)) < 1e-6);
    }
    // Turning: the same sizes, whichever way the view looks
    gc::GlobeCamera turned = camera;
    turned.heading += 100.0;
    turned.tilt = 40.0;
    const gsh::Plan turned_plan = gsh::plan_cascades(turned, sun, 1.0, 20000.0, reach);
    REQUIRE(turned_plan.cascades.size() == plan.cascades.size());
    for (std::size_t i = 0; i < plan.cascades.size(); ++i) {
        CHECK(turned_plan.cascades[i].half_size == plan.cascades[i].half_size);
    }
}

TEST_CASE("shadows: the Shadow block, and where a point falls in the map as the pass draws it") {
    const gc::GlobeCamera camera = low_camera();
    const Vec3 sun = afternoon_sun(camera);
    const gsh::Plan plan = gsh::plan_cascades(camera, sun, 1.0, 20000.0, 3000.0);
    REQUIRE(plan.cascades.size() == 4);

    // No cascades: all naught, so the shaders find no shadows
    const std::vector<float> none = gsh::uniforms(gsh::Plan(), false);
    REQUIRE(none.size() == gsh::SHADOW_UNIFORM_FLOATS);
    for (float v : none) {
        CHECK(v == 0.0f);
    }
    std::vector<float> u = gsh::uniforms(plan, false);
    REQUIRE(u.size() == gsh::SHADOW_UNIFORM_FLOATS);
    CHECK(u[0] == 1.0f);
    CHECK(u[1] == 0.0f);
    CHECK(gsh::uniforms(plan, true)[1] == 1.0f);
    CHECK(u[2] == 4.0f);
    CHECK(u[3] == static_cast<float>(1.0 / gsh::MAP_SIZE));
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) {
            CHECK(u[static_cast<std::size_t>(4 + 4 * r + k)] ==
                  static_cast<float>(plan.light.m[r][k]));
        }
    }
    CHECK(u[7] == 20000.0f);
    CHECK(u[11] == static_cast<float>(20000.0 * (1.0 - gsh::FADE)));
    for (std::size_t i = 0; i < 4; ++i) {
        const gsh::Cascade& c = plan.cascades[i];
        CHECK(u[16 + 4 * i] == static_cast<float>(c.centre_x));
        CHECK(u[17 + 4 * i] == static_cast<float>(c.centre_y));
        CHECK(u[18 + 4 * i] == static_cast<float>(1.0 / c.half_size));
        CHECK(u[19 + 4 * i] == static_cast<float>(c.far_depth));
        CHECK(u[32 + 4 * i] == static_cast<float>(c.z_top));
        CHECK(u[33 + 4 * i] == static_cast<float>(1.0 / (c.z_top - c.z_bottom)));
        CHECK(u[34 + 4 * i] == static_cast<float>(c.texel()));
    }

    // Points along the view's axis: in the cascade of their depth; none past the distance
    const Vec3 eye = camera.eye();
    const Vec3 forward = camera.axes().forward;
    for (std::size_t i = 0; i < 4; ++i) {
        const gsh::Cascade& c = plan.cascades[i];
        const double depth = 0.5 * (c.near_depth + c.far_depth);
        const gsh::MapPoint at = gsh::map_point(plan, eye, eye + forward * depth, depth);
        CHECK(at.cascade == static_cast<int>(i));
        CHECK(at.depth > 0.0);
        CHECK(at.depth < 1.0);
    }
    CHECK(gsh::map_point(plan, eye, eye + forward * 20001.0, 20001.0).cascade == -1);

    // The pass draws a caster where map_point looks it up: a mesh's chunk at a point in the
    // second cascade, a surface tile round a point in the third, and one far off
    const Vec3 mesh_point = eye + forward * 30.0 + camera.axes().right * 4.0;
    const Vec3 tile_point = eye + forward * 900.0 - camera.axes().cam_up * 50.0;
    const Vec3 tile_origin = tile_point + Vec3{120.0, -80.0, 40.0};
    const Vec3 far_off = eye + forward * 9.0e5;
    std::vector<gsh::Caster> casters(3);
    casters[0].draw = {gd::PIPELINE_MESH_SHADOW, 11, 12, 36, 0, 0, 0};
    casters[0].centre = mesh_point;
    casters[0].radius = 10.0;
    casters[1].draw = {gd::PIPELINE_SURFACE_SHADOW, 21, 22, 600, 0, 0, 0};
    casters[1].centre = tile_origin;
    casters[1].radius = 400.0;
    casters[1].origin = tile_origin;
    casters[2].draw = {gd::PIPELINE_MESH_SHADOW, 31, 32, 36, 0, 0, 0};
    casters[2].centre = far_off;
    casters[2].radius = 10.0;
    const gd::RenderPass pass = gsh::shadow_pass(plan, 7, eye, casters, Mat4::identity());
    CHECK(pass.target == 7);
    REQUIRE(pass.slices.size() == 4);
    int far_drawn = 0;
    for (std::size_t k = 0; k < 4; ++k) {
        const gd::DepthSlice& slice = pass.slices[k];
        CHECK(slice.viewport == plan.cascades[k].viewport);
        CHECK(slice.draw_uniforms.size() == slice.draws.size() * gd::DRAW_UNIFORM_FLOATS);
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            far_drawn += slice.draws[i].vertex_buffer == 31 ? 1 : 0;
        }
    }
    CHECK(far_drawn == 0);
    struct Look {
        Vec3 point;
        double depth;
        int vertex_buffer;
    };
    for (const Look& look : {Look{mesh_point, 30.0, 11}, Look{tile_point, 900.0, 21}}) {
        const gsh::MapPoint at = gsh::map_point(plan, eye, look.point, look.depth);
        REQUIRE(at.cascade >= 0);
        const gd::DepthSlice& slice = pass.slices[static_cast<std::size_t>(at.cascade)];
        bool found = false;
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            if (slice.draws[i].vertex_buffer != look.vertex_buffer) {
                continue;
            }
            found = true;
            const gd::Row row = row_of(slice, i);
            std::array<double, 4> clip{};
            if (slice.draws[i].pipeline == gd::PIPELINE_MESH_SHADOW) {
                // mesh.vert: the view's rotation from the eye, then the projection; white
                const Vec3 rel = look.point - eye;
                const std::array<double, 4> view = apply(row, 0, {rel.x, rel.y, rel.z, 1.0});
                clip = apply(row, 16, view);
                CHECK(row[32] == 1.0f);
                CHECK(row[35] == 1.0f);
                const Vec3 eye_back = {row[48] + static_cast<double>(row[52]),
                                       row[49] + static_cast<double>(row[53]),
                                       row[50] + static_cast<double>(row[54])};
                CHECK(norm(eye_back - eye) < 1e-3);
            } else {
                // surface.vert: positions from the tile's origin
                const Vec3 rel = look.point - tile_origin;
                clip = apply(row, 0, {rel.x, rel.y, rel.z, 1.0});
            }
            const std::array<double, 3> m = in_map(clip, slice.viewport);
            CHECK(m[0] == doctest::Approx(at.x).epsilon(1e-5));
            CHECK(m[1] == doctest::Approx(at.y).epsilon(1e-5));
            CHECK(m[2] == doctest::Approx(at.depth).epsilon(1e-4));
        }
        CHECK(found);
    }

    // The signature: the same draws and rows, the same number
    const std::uint64_t first = gsh::signature(pass);
    CHECK(gsh::signature(gsh::shadow_pass(plan, 7, eye, casters, Mat4::identity())) == first);
    std::vector<gsh::Caster> fewer = casters;
    fewer.pop_back(); // drawn nowhere anyway
    CHECK(gsh::signature(gsh::shadow_pass(plan, 7, eye, fewer, Mat4::identity())) == first);
    fewer.pop_back();
    CHECK(gsh::signature(gsh::shadow_pass(plan, 7, eye, fewer, Mat4::identity())) != first);
    CHECK(gsh::signature(gsh::shadow_pass(plan, 8, eye, casters, Mat4::identity())) != first);
    CHECK(gsh::signature(gsh::shadow_pass(plan, 7, eye + Vec3{0.5, 0.0, 0.0}, casters,
                                          Mat4::identity())) != first);
}

TEST_CASE("the scene's shadows: a pass before the screen's, drawn again only when it changes") {
    StillHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    scene.camera.lon = 10.0;
    scene.camera.lat = 0.0;
    scene.camera.height = 300.0;
    scene.camera.tilt = 60.0;
    gd::RecordingDevice device;

    // The flat look: no shadows, one pass
    CHECK(scene.light.shadows);
    CHECK(scene.light.shadow_distance == 0.0);
    gd::Frame frame = scene.render(device);
    REQUIRE(frame.passes.size() == 1);
    CHECK(frame.passes[0].shadow_map == 0);
    CHECK(frame.passes[0].shadow_uniforms.empty());
    CHECK(scene.shadow_map == 0);

    // Lit: the shadow pass first, into the map, which the screen's pass then reads
    scene.set_lighting(true);
    frame = scene.render(device);
    REQUIRE(frame.passes.size() == 2);
    const int map = scene.shadow_map;
    CHECK(map != 0);
    CHECK(device.depth_targets.count(map) == 1);
    CHECK(device.textures.at(map) == std::pair<int, int>(gsh::MAP_SIZE, gsh::MAP_SIZE));
    CHECK(frame.passes[0].target == map);
    CHECK(frame.passes[0].slices.size() == scene.shadow_plan.cascades.size());
    CHECK(frame.passes[1].target == 0);
    CHECK(frame.passes[1].shadow_map == map);
    REQUIRE(frame.passes[1].shadow_uniforms.size() == gsh::SHADOW_UNIFORM_FLOATS);
    CHECK(frame.passes[1].shadow_uniforms[0] == 1.0f);
    // The automatic distance: 40 times the height above the sea
    CHECK(scene.shadow_plan.distance == doctest::Approx(12000.0));

    // Nothing changed: the map holds it already
    frame = scene.render(device);
    REQUIRE(frame.passes.size() == 1);
    CHECK(frame.passes[0].shadow_map == map);

    // A box in view casts: drawn into the map with the meshes' shadow pipeline
    const double d = 10.0 / 111320.0;
    go::MeshItem box;
    const gm::Geodetic centre =
        gm::point_to_geodetic(scene.camera.eye() + scene.camera.axes().forward * 600.0);
    for (const double h : {0.0, 100.0}) {
        box.points.push_back({centre.lon - d, centre.lat - d, h});
        box.points.push_back({centre.lon + d, centre.lat - d, h});
        box.points.push_back({centre.lon + d, centre.lat + d, h});
        box.points.push_back({centre.lon - d, centre.lat + d, h});
    }
    box.triangles = {{0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6},
                     {3, 0, 4}, {3, 4, 7}, {4, 5, 6}, {4, 6, 7}, {0, 2, 1}, {0, 3, 2}};
    box.altitude_mode = "msl";
    scene.add_object(box, "box");
    int cast = 0;
    for (int i = 0; i < 5 && cast == 0; ++i) {
        frame = scene.render(device);
        if (frame.passes.size() == 2) {
            cast = count_pipeline(frame.passes[0], gd::PIPELINE_MESH_SHADOW);
        }
    }
    CHECK(cast > 0);
    CHECK(scene.shadow_map == map);

    // A distance of its own; 0 again for the automatic one
    CHECK_THROWS_AS(scene.set_shadow_distance(-1.0), std::invalid_argument);
    CHECK_THROWS_AS(scene.set_shadow_distance(std::numeric_limits<double>::quiet_NaN()),
                    std::invalid_argument);
    CHECK_THROWS_AS(scene.set_shadow_distance(std::numeric_limits<double>::infinity()),
                    std::invalid_argument);
    scene.set_shadow_distance(3000.0);
    frame = scene.render(device);
    CHECK(scene.shadow_plan.distance == 3000.0);
    CHECK(frame.passes.size() == 2);
    scene.set_shadow_distance(0.0);
    frame = scene.render(device);
    CHECK(scene.shadow_plan.distance == doctest::Approx(12000.0));

    // Off: one pass, and the map given back
    scene.set_shadows(false);
    frame = scene.render(device);
    REQUIRE(frame.passes.size() == 1);
    CHECK(frame.passes[0].shadow_map == 0);
    CHECK(scene.shadow_map == 0);
    CHECK(device.depth_targets.empty());
    CHECK(device.textures.count(map) == 0);

    // The device lost: a new map, drawn again
    scene.set_shadows(true);
    frame = scene.render(device);
    CHECK(frame.passes.size() == 2);
    scene.gpu_lost();
    CHECK(scene.shadow_map == 0);
    gd::RecordingDevice fresh;
    frame = scene.render(fresh);
    REQUIRE(frame.passes.size() == 2);
    CHECK(frame.passes[0].target == scene.shadow_map);
    CHECK(fresh.depth_targets.count(scene.shadow_map) == 1);

    // A device without depth targets: lit, without shadows
    gd::RecordingDevice plain;
    plain.caps.depth_targets = false;
    scene.gpu_lost();
    frame = scene.render(plain);
    REQUIRE(frame.passes.size() == 1);
    CHECK(frame.passes[0].shadow_map == 0);
    CHECK(scene.shadow_map == 0);
}
